#include "target-instrumentation.h"

#include <string>
#include <vector>

namespace TargetInstrumentation {

	bool g_skipNonHeapChecks = false;
	bool g_disableOverallMemCount = false;
	bool g_disableTargetMemCount = false;
    bool g_disableALLWriteInstrumentation = false;

	/* ===================================================================== */
	/* Register functions to track                                           */
	/* ===================================================================== */

    #if !PIN_LOCKED
        static constexpr ADDRINT VERSION_ACTIVE     = 0; // Safe default (syscalls/exceptions reset here)
        static constexpr ADDRINT VERSION_INACTIVE   = 1; // Fast path: zero active buffers
        REG g_versionReg                            = REG_INVALID();

        enum class MarkerVersionEffect : uint8_t {
            None          = 0,
            ForceActive   = 1, // add_approx: unconditionally exit into VERSION_ACTIVE
            CheckInactive = 2  // remove_approx / end_level / start_level / next_period: switch to 1 if empty
        };

        static ADDRINT PIN_FAST_ANALYSIS_CALL GetTargetVersion() {
            #if !CAUTIOUS_RANGE_CHECK
                return (g_targetBounds.slots[0].span == 0) ? VERSION_INACTIVE : VERSION_ACTIVE;
            #else
                return (g_targetBounds.slots[0].end == 0) ? VERSION_INACTIVE : VERSION_ACTIVE;
            #endif
        }
    #endif

    struct MarkerRange {
        ADDRINT start;
        ADDRINT end;
    #if !PIN_LOCKED
        MarkerVersionEffect versionEffect;
    #endif
    };

	struct MarkerHook {
		const char* name;
		AFUNPTR     callback;
		UINT32      argCount;
		#if PIN_LOCKED
			BOOL        passThreadId;
		#endif
	};

	static std::vector<MarkerRange> g_markerRanges; //likely not worth it to use std::map, too few ranges; also, appearantly not easily safe to try and use ApproxSS range as a whole

	static const MarkerHook kMarkerHooks[] = {
        { "start_level",              (AFUNPTR)PintoolControl::start_level,              1 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "end_level",                (AFUNPTR)PintoolControl::end_level,                0 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "add_approx",               (AFUNPTR)PintoolControl::add_approx,               6 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "remove_approx",            (AFUNPTR)PintoolControl::remove_approx,            3 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "next_period",              (AFUNPTR)PintoolControl::next_period,              2 IF_COMMA_PIN_LOCKED(FALSE) },
        { "enable_global_injection",  (AFUNPTR)PintoolControl::enable_global_injection,  0 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "disable_global_injection", (AFUNPTR)PintoolControl::disable_global_injection, 0 IF_COMMA_PIN_LOCKED(TRUE)  },
    #if ENABLE_PASSIVE_INJECTION
        { "mark_time",                (AFUNPTR)PintoolControl::mark_time,                2 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "promote_approx",           (AFUNPTR)PintoolControl::promote_approx,           3 IF_COMMA_PIN_LOCKED(TRUE)  },
        { "demote_approx",            (AFUNPTR)PintoolControl::demote_approx,            3 IF_COMMA_PIN_LOCKED(TRUE)  },
    #else
        { "mark_time",                (AFUNPTR)PintoolControl::mark_time_disabled,       0 IF_COMMA_PIN_LOCKED(FALSE) },
        { "promote_approx",           (AFUNPTR)PintoolControl::promote_approx_disabled,  0 IF_COMMA_PIN_LOCKED(FALSE) },
        { "demote_approx",            (AFUNPTR)PintoolControl::demote_approx_disabled,   0 IF_COMMA_PIN_LOCKED(FALSE) },
    #endif
    };

    static VOID RecordMarkerRange(const RTN rtn
	#if !PIN_LOCKED
		, const MarkerVersionEffect versionEffect = MarkerVersionEffect::None
	#endif
	) {
		const ADDRINT start = RTN_Address(rtn);
		const USIZE   size  = RTN_Size(rtn);
		if (size > 0) {
			g_markerRanges.push_back({
				start, start + size
			#if !PIN_LOCKED
				, versionEffect
			#endif
			});
		}
	}

    static const MarkerRange* FindMarkerRange(const ADDRINT addr) {
		for (const MarkerRange& r : g_markerRanges) {
			if (addr >= r.start && addr < r.end) {
				return &r;
			}
		}
		return nullptr;
	}

	/*static BOOL IsInMarkerRoutine(const ADDRINT addr) {
		for (const MarkerRange& r : g_markerRanges) {
			if (addr >= r.start && addr < r.end) {
				return TRUE;
			}
		}
		return FALSE;
	}*/

	// Optional: use in Trace to skip the caller's 8-byte `call` stack push
	static BOOL IsMarkerEntry(const ADDRINT addr) {
		for (const MarkerRange& r : g_markerRanges) {
			if (addr == r.start) {
				return TRUE;
			}
		}
		return FALSE;
	}

	static const char   kMarkerNamespace[]  = "ApproxSS::";
	static const size_t kMarkerNamespaceLen = sizeof(kMarkerNamespace) - 1;

    VOID Routine(const RTN rtn, VOID* v) {
		std::string rawName = RTN_Name(rtn);

		// Fast-reject: both Itanium (_ZN8ApproxSS...) and MSVC (...ApproxSS@@...)
		// mangled names contain the literal namespace substring.
		if (rawName.find("ApproxSS") == std::string::npos) {
			return;
		}

		// Strip "@plt" before undecorating, otherwise PIN_UndecorateSymbolName
		// fails to demangle ELF PLT stub names.
		BOOL isPlt = FALSE;
		const size_t pltPos = rawName.find("@plt");
		if (pltPos != std::string::npos) {
			isPlt = TRUE;
			rawName.erase(pltPos);
		} else {
			const SEC sec = RTN_Sec(rtn);
			isPlt = SEC_Valid(sec) && (SEC_Name(sec).find(".plt") != std::string::npos);
		}

		// Produces "ApproxSS::start_level", stripping parameter types/overloads
		const std::string undecorated =
			PIN_UndecorateSymbolName(rawName, UNDECORATION_NAME_ONLY);

		if (undecorated.compare(0, kMarkerNamespaceLen, kMarkerNamespace) != 0) {
			return;
		}

		const std::string funcName = undecorated.substr(kMarkerNamespaceLen);

		#if !PIN_LOCKED
			MarkerVersionEffect versionEffect = MarkerVersionEffect::None;
			if (!isPlt) {
				if (funcName == "add_approx"
					#if ENABLE_PASSIVE_INJECTION
						|| funcName == "promote_approx"
					#endif
				) {
					versionEffect = MarkerVersionEffect::ForceActive;
				} else if (funcName == "remove_approx" ||
				           funcName == "end_level"     ||
				           funcName == "start_level"   ||
				           funcName == "next_period"
					#if ENABLE_PASSIVE_INJECTION
						|| funcName == "demote_approx"
					#endif
				) {
					versionEffect = MarkerVersionEffect::CheckInactive;
				}
				// mark_time (and disabled passive stubs when !ENABLE_PASSIVE_INJECTION)
				// intentionally stay MarkerVersionEffect::None.
			}
			RecordMarkerRange(rtn, versionEffect);
		#else
			RecordMarkerRange(rtn);
		#endif

		if (isPlt) {
			return;
		}

		#if !PIN_LOCKED
			const bool layersDisabled =
				g_disableOverallMemCount
				#if BUFFERS_LAYERED_COUNTER
					&& g_disableTargetMemCount
				#endif
				;

			if (layersDisabled && (funcName == "start_level" || funcName == "end_level")) {
				RTN_Open(rtn);
				const INS head = RTN_InsHead(rtn);
				if (INS_Valid(head)) {
					if (funcName == "start_level") {
						INS_InsertCall(head, IPOINT_BEFORE, (AFUNPTR)PintoolControl::StartLevelFast,
						               IARG_FAST_ANALYSIS_CALL, IARG_END);
					} else {
						#if ENABLE_FAST_READ_SKIP
							INS_InsertIfCall(head, IPOINT_BEFORE, (AFUNPTR)PintoolControl::EndLevelFastIf,
							                 IARG_FAST_ANALYSIS_CALL, IARG_END);
							INS_InsertThenCall(head, IPOINT_BEFORE, (AFUNPTR)PintoolControl::EndLevelFastThen,
							                   IARG_FAST_ANALYSIS_CALL, IARG_END);
						#else
							INS_InsertCall(head, IPOINT_BEFORE, (AFUNPTR)PintoolControl::EndLevelFast,
							               IARG_FAST_ANALYSIS_CALL, IARG_END);
						#endif
					}
				}
				RTN_Close(rtn);
				return;
			}
		#endif

		for (const MarkerHook& hook : kMarkerHooks) {
			if (funcName != hook.name) {
				continue;
			}

			if (hook.callback != nullptr) {
				IARGLIST args = IARGLIST_Alloc();
				#if PIN_LOCKED
					if (hook.passThreadId) {
						IARGLIST_AddArguments(args, IF_PIN_LOCKED_COMMA(IARG_THREAD_ID) IARG_END);
					}
				#endif

				for (UINT32 i = 0; i < hook.argCount; ++i) {
					IARGLIST_AddArguments(args, IARG_FUNCARG_ENTRYPOINT_VALUE, i, IARG_END);
				}

				RTN_Open(rtn);
				RTN_InsertCall(rtn, IPOINT_BEFORE, hook.callback, IARG_IARGLIST, args, IARG_END);
				RTN_Close(rtn);

				IARGLIST_Free(args);
			}

			return;
		}
	}

	/* ===================================================================== */
	/* Memory Access Instrumentation                                         */
	/* ===================================================================== */

	// Batched BBL total-byte updates (called at most once per BBL)
	static VOID PIN_FAST_ANALYSIS_CALL AddBblRead(IF_PIN_LOCKED_COMMA(const THREADID tid) const UINT32 readBytes) {
		AccessHandler::AddTotalReadBytes(IF_PIN_LOCKED_COMMA(tid) readBytes);
	}

	static VOID PIN_FAST_ANALYSIS_CALL AddBblWrite(IF_PIN_LOCKED_COMMA(const THREADID tid) const UINT32 writeBytes) {
		AccessHandler::AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(tid) writeBytes);
	}

	[[gnu::optimize("no-tree-slp-vectorize")]]
	static VOID PIN_FAST_ANALYSIS_CALL AddBblBoth(IF_PIN_LOCKED_COMMA(const THREADID tid) const UINT32 readBytes, const UINT32 writeBytes) {
		AccessHandler::AddTotalReadBytes(IF_PIN_LOCKED_COMMA(tid) readBytes);
		AccessHandler::AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(tid) writeBytes);
	}

	// Fallback only for predicated / variable-size instructions
    static ADDRINT PIN_FAST_ANALYSIS_CALL CheckAndCountReadPred(IF_PIN_LOCKED_COMMA(const THREADID tid) const ADDRINT ea, const UINT32 size, const BOOL executing) {
        const ADDRINT isExec = static_cast<ADDRINT>(executing != 0);
        const UINT32 mask    = -static_cast<UINT32>(isExec);
        const UINT32 effSize = size & mask;
        AccessHandler::AddTotalReadBytes(IF_PIN_LOCKED_COMMA(tid) effSize);

        #if !CAUTIOUS_RANGE_CHECK
            return CheckTargetRangeInline(ea) & isExec;
        #else
            return CheckTargetRangeInline(ea, effSize);
        #endif
    }

    static ADDRINT PIN_FAST_ANALYSIS_CALL CheckAndCountWritePred(IF_PIN_LOCKED_COMMA(const THREADID tid) const ADDRINT ea, const UINT32 size, const BOOL executing) {
        const ADDRINT isExec = static_cast<ADDRINT>(executing != 0);
        const UINT32 mask    = -static_cast<UINT32>(isExec);
        const UINT32 effSize = size & mask;
        AccessHandler::AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(tid) effSize);

        #if !CAUTIOUS_RANGE_CHECK
            return CheckTargetRangeInline(ea) & isExec;
        #else
            return CheckTargetRangeInline(ea, effSize);
        #endif
    }

   VOID Trace(TRACE trace, VOID* v) {
		const bool skipNonHeap     = g_skipNonHeapChecks;
		const bool disableWritInst = g_disableALLWriteInstrumentation;
		const bool countOverallMem = !g_disableOverallMemCount;
	#if !PIN_LOCKED
		const ADDRINT traceVersion = TRACE_Version(trace);
		const bool    isInactive   = (traceVersion == VERSION_INACTIVE);
	#endif

	#if ENABLE_FAST_READ_SKIP
		const auto selectFastReadIf = [](const BOOL isSimd, const UINT32 size) -> AFUNPTR {
			if (!isSimd) {
				return nullptr;
			}
			switch (size) {
				case 8:  return (AFUNPTR)FastReadSkip::CheckOrFastSkipReadSIMD<8>;
				case 16: return (AFUNPTR)FastReadSkip::CheckOrFastSkipReadSIMD<16>;
				case 32: return (AFUNPTR)FastReadSkip::CheckOrFastSkipReadSIMD<32>;
				case 64: return (AFUNPTR)FastReadSkip::CheckOrFastSkipReadSIMD<64>;
				default: return nullptr;
			}
		};
	#endif

		for (BBL bbl = TRACE_BblHead(trace); BBL_Valid(bbl); bbl = BBL_Next(bbl)) {
			if (const MarkerRange* marker = FindMarkerRange(BBL_Address(bbl))) {
			#if !PIN_LOCKED
				if (marker->versionEffect == MarkerVersionEffect::ForceActive &&
				    traceVersion == VERSION_INACTIVE) {
					for (INS ins = BBL_InsHead(bbl); INS_Valid(ins); ins = INS_Next(ins)) {
						if (INS_IsRet(ins)) {
							if (INS_Address(ins) != marker->start) {
								INS_InsertCall(
									ins, IPOINT_BEFORE, (AFUNPTR)GetTargetVersion,
									IARG_FAST_ANALYSIS_CALL,
									IARG_CALL_ORDER, CALL_ORDER_FIRST,
									IARG_RETURN_REGS, g_versionReg,
									IARG_END);
								INS_InsertVersionCase(
									ins, g_versionReg, VERSION_ACTIVE, VERSION_ACTIVE,
									IARG_CALL_ORDER, CALL_ORDER_LAST,
									IARG_END);
							} else {
								// Single-instruction `ret` stub: cannot use INS_InsertVersionCase
								// on marker->start without re-executing RTN_InsertCall.
								BBL_SetTargetVersion(bbl, VERSION_ACTIVE);
							}
						}
					}
				} else if (marker->versionEffect == MarkerVersionEffect::CheckInactive &&
				           traceVersion == VERSION_ACTIVE) {
					for (INS ins = BBL_InsHead(bbl); INS_Valid(ins); ins = INS_Next(ins)) {
						if (INS_IsRet(ins) && INS_Address(ins) != marker->start) {
							INS_InsertCall(
								ins, IPOINT_BEFORE, (AFUNPTR)GetTargetVersion,
								IARG_FAST_ANALYSIS_CALL,
								IARG_CALL_ORDER, CALL_ORDER_FIRST,
								IARG_RETURN_REGS, g_versionReg,
								IARG_END);
							INS_InsertVersionCase(
								ins, g_versionReg, VERSION_INACTIVE, VERSION_INACTIVE,
								IARG_CALL_ORDER, CALL_ORDER_LAST,
								IARG_END);
						}
					}
				}
			#endif
				continue;
			}

		#if !PIN_LOCKED
			if (isInactive && !countOverallMem) {
				continue; // Pure uninstrumented Pin JIT execution
			}
		#endif

			UINT32 bblReadBytes  = 0;
			UINT32 bblWriteBytes = 0;

			for (INS ins = BBL_InsHead(bbl); INS_Valid(ins); ins = INS_Next(ins)) {
				// Optional: exclude the 8-byte return-address push of calls into markers
				if (INS_IsDirectCall(ins) && IsMarkerEntry(INS_DirectControlFlowTargetAddress(ins))) {
					continue;
				}

				const UINT32 memOperands = INS_MemoryOperandCount(ins);
				if (memOperands == 0) continue;

				const BOOL isPredicated = INS_IsPredicated(ins);
				const BOOL isScattered  = INS_HasScatteredMemoryAccess(ins);
				const REG  segReg       = skipNonHeap ? INS_SegmentRegPrefix(ins) : REG_INVALID();
				const bool isTlsSeg     = (segReg == REG_SEG_FS || segReg == REG_SEG_GS);

				// Iterate over each memory operand of the instruction.
				// Note: a single memory operand can be both read and written (e.g., incl (%eax)),
				// in which case we account for and instrument both the read and the write.
				for (UINT32 memOp = 0; memOp < memOperands; ++memOp) {
					const BOOL isRead  = INS_MemoryOperandIsRead(ins, memOp);
					const BOOL isWrite = !disableWritInst && INS_MemoryOperandIsWritten(ins, memOp);
					if (!isRead && !isWrite) continue;

					if (isScattered) {
						const UINT32 op = INS_MemoryOperandIndexToOperandIndex(ins, memOp);
						if (isRead) {
							INS_InsertPredicatedCall(
								ins, IPOINT_BEFORE, (AFUNPTR)AccessHandler::HandleMemoryReadScattered,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MULTI_ELEMENT_OPERAND, op,
								IARG_END);
						}
						if (isWrite) {
							INS_InsertPredicatedCall(
								ins, IPOINT_BEFORE, (AFUNPTR)AccessHandler::HandleMemoryWriteScattered,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MULTI_ELEMENT_OPERAND, op,
								IARG_END);
						}
						continue;
					}

					const UINT32 staticSize = static_cast<UINT32>(INS_MemoryOperandSize(ins, memOp));
					const BOOL   canBatch   = (!isPredicated && staticSize > 0);

					if (canBatch) {
						if (countOverallMem) {
							if (isRead)  bblReadBytes  += staticSize;
							if (isWrite) bblWriteBytes += staticSize;
						}

					#if !PIN_LOCKED
						if (isInactive) {
							continue; // No active approximate buffers: skip target range checks
						}
					#endif

						if (skipNonHeap) {
							// Per-operand filter: e.g., indirect `call *(%rax)` keeps the (%rax) read
							// instrumented while skipping only the return-address push to (%rsp).
							const bool isCallStackWrite = isWrite && !isRead && INS_IsCall(ins);
							const bool isRetStackRead   = isRead && !isWrite && INS_IsRet(ins);
							if (isCallStackWrite || isRetStackRead || isTlsSeg) {
								continue;
							}

							const UINT32 opIdx    = INS_MemoryOperandIndexToOperandIndex(ins, memOp);
							const REG    baseReg  = INS_OperandMemoryBaseReg(ins, opIdx);
							const REG    indexReg = INS_OperandMemoryIndexReg(ins, opIdx);
							if (baseReg == REG_STACK_PTR || baseReg == REG_INST_PTR ||
							    (baseReg == REG_INVALID() && indexReg == REG_INVALID())) {
								continue;
							}
						}

						const BOOL isSimd = (INS_MemoryOperandElementCount(ins, memOp) > 1);

						if (isRead) {
							const AFUNPTR thenFn = isSimd
								? (AFUNPTR)AccessHandler::HandleMemoryReadSIMD
								: (AFUNPTR)AccessHandler::HandleMemoryRead;

						#if ENABLE_FAST_READ_SKIP
							const AFUNPTR fastIfFn = selectFastReadIf(isSimd, staticSize);
							if (fastIfFn != nullptr) {
								INS_InsertIfCall(
									ins, IPOINT_BEFORE, fastIfFn,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_EA, memOp,
									IARG_END);
							} else
						#endif
							{
								INS_InsertIfCall(
									ins, IPOINT_BEFORE, (AFUNPTR)IsInTargetRange,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_EA, memOp,
								#if CAUTIOUS_RANGE_CHECK
									IARG_UINT32, staticSize,
								#endif
									IARG_END);
							}

							INS_InsertThenCall(
								ins, IPOINT_BEFORE, thenFn,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_UINT32, staticSize,
								IARG_END);
						}

						if (isWrite) {
							const AFUNPTR thenFn = isSimd
								? (AFUNPTR)AccessHandler::HandleMemoryWriteSIMD
								: (AFUNPTR)AccessHandler::HandleMemoryWrite;

							INS_InsertIfCall(
								ins, IPOINT_BEFORE, (AFUNPTR)IsInTargetRange,
								IARG_FAST_ANALYSIS_CALL,
								IARG_MEMORYOP_EA, memOp,
							#if CAUTIOUS_RANGE_CHECK
								IARG_UINT32, staticSize,
							#endif
								IARG_END);

							INS_InsertThenCall(
								ins, IPOINT_BEFORE, thenFn,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_UINT32, staticSize,
								IARG_END);
						}
					} else {
					#if !PIN_LOCKED
						if (isInactive) {
							// countOverallMem is guaranteed true here: count executed bytes only
							if (isRead && isWrite) {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblBoth,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_SIZE, memOp,
									IARG_MEMORYOP_SIZE, memOp,
									IARG_END);
							} else if (isRead) {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblRead,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_SIZE, memOp,
									IARG_END);
							} else if (isWrite) {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblWrite,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_SIZE, memOp,
									IARG_END);
							}
							continue;
						}
					#endif

						if (!countOverallMem && skipNonHeap) {
							if (isTlsSeg) {
								continue;
							}

							const UINT32 opIdx    = INS_MemoryOperandIndexToOperandIndex(ins, memOp);
							const REG    baseReg  = INS_OperandMemoryBaseReg(ins, opIdx);
							const REG    indexReg = INS_OperandMemoryIndexReg(ins, opIdx);
							if (baseReg == REG_STACK_PTR || baseReg == REG_INST_PTR ||
							    (baseReg == REG_INVALID() && indexReg == REG_INVALID())) {
								continue;
							}
						}

						const BOOL isSimd = (INS_MemoryOperandElementCount(ins, memOp) > 1);

						if (isRead) {
							const AFUNPTR thenFn = isSimd
								? (AFUNPTR)AccessHandler::HandleMemoryReadSIMD
								: (AFUNPTR)AccessHandler::HandleMemoryRead;

							if (countOverallMem) {
								INS_InsertIfPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)CheckAndCountReadPred,
									IARG_FAST_ANALYSIS_CALL,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_MEMORYOP_EA, memOp,
									IARG_MEMORYOP_SIZE, memOp,
									IARG_EXECUTING,
									IARG_END);
							} else {
							#if ENABLE_FAST_READ_SKIP
								const AFUNPTR fastIfFn = selectFastReadIf(isSimd, staticSize);
								if (fastIfFn != nullptr) {
									INS_InsertIfPredicatedCall(
										ins, IPOINT_BEFORE, fastIfFn,
										IARG_FAST_ANALYSIS_CALL,
										IARG_MEMORYOP_EA, memOp,
										IARG_END);
								} else
							#endif
								{
									INS_InsertIfPredicatedCall(
										ins, IPOINT_BEFORE, (AFUNPTR)IsInTargetRange,
										IARG_FAST_ANALYSIS_CALL,
										IARG_MEMORYOP_EA, memOp,
									#if CAUTIOUS_RANGE_CHECK
										IARG_MEMORYOP_SIZE, memOp,
									#endif
										IARG_END);
								}
							}

							INS_InsertThenCall(
								ins, IPOINT_BEFORE, thenFn,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_MEMORYOP_SIZE, memOp,
								IARG_END);
						}

						if (isWrite) {
							const AFUNPTR thenFn = isSimd
								? (AFUNPTR)AccessHandler::HandleMemoryWriteSIMD
								: (AFUNPTR)AccessHandler::HandleMemoryWrite;

							if (countOverallMem) {
								INS_InsertIfPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)CheckAndCountWritePred,
									IARG_FAST_ANALYSIS_CALL,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_MEMORYOP_EA, memOp,
									IARG_MEMORYOP_SIZE, memOp,
									IARG_EXECUTING,
									IARG_END);
							} else {
								INS_InsertIfPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)IsInTargetRange,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_EA, memOp,
								#if CAUTIOUS_RANGE_CHECK
									IARG_MEMORYOP_SIZE, memOp,
								#endif
									IARG_END);
							}

							INS_InsertThenCall(
								ins, IPOINT_BEFORE, thenFn,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_MEMORYOP_SIZE, memOp,
								IARG_END);
						}
					}
				}
			}

			// Batched total-byte update for all non-predicated fixed-size ops in this BBL
			if (countOverallMem) {
				if (bblReadBytes > 0 && bblWriteBytes > 0) {
					BBL_InsertCall(
						bbl, IPOINT_ANYWHERE, (AFUNPTR)AddBblBoth,
						IARG_FAST_ANALYSIS_CALL,
						IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
						IARG_UINT32, bblReadBytes,
						IARG_UINT32, bblWriteBytes,
						IARG_END);
				} else if (bblReadBytes > 0) {
					BBL_InsertCall(
						bbl, IPOINT_ANYWHERE, (AFUNPTR)AddBblRead,
						IARG_FAST_ANALYSIS_CALL,
						IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
						IARG_UINT32, bblReadBytes,
						IARG_END);
				} else if (bblWriteBytes > 0) {
					BBL_InsertCall(
						bbl, IPOINT_ANYWHERE, (AFUNPTR)AddBblWrite,
						IARG_FAST_ANALYSIS_CALL,
						IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
						IARG_UINT32, bblWriteBytes,
						IARG_END);
				}
			}
		}
	}

}