/*
 *  This file contains an ISA-portable PIN tool for injecting memory faults.
 */

#include <stdio.h>
#include "pin.H"
#include <set>
#include <map>
#include <stack>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <unistd.h>
#include <iomanip>
#include <ctime>
#include <sstream>
#include "approximate-buffer.h"
#include "approximate-buffer-map-record.h"
#include "approximate-buffer-array-record.h"
#include "configuration-input.h"
#include "compiling-options.h"

#include "approx-globals.h"
#include "thread-control.h"
#include "pintool-control.h"
#include "access-handler.h"


// This function is called before every instruction is executed
namespace TargetInstrumentation {

	bool g_skipNonHeapChecks = false;

	/* ===================================================================== */
	/* Register functions to track										   	 */
	/* ===================================================================== */

	struct MarkerRange {
		ADDRINT start;
		ADDRINT end;
	};

	struct MarkerHook {
		const char* name;
		AFUNPTR     callback;
		UINT32      argCount;
		#if PIN_LOCKED
			BOOL        passThreadId;
		#endif
		#if NARROW_ACCESS_INSTRUMENTATION
			BOOL        enableAccess;
		#endif
	};

	static std::vector<MarkerRange> g_markerRanges; //likely not worth it to use std::map, too few ranges; also, appearantly not easily safe to try and use ApproxSS range as a whole

	static const MarkerHook kMarkerHooks[] = {
		{ "start_level",              (AFUNPTR)PintoolControl::start_level,              1 IF_COMMA_PIN_LOCKED(TRUE)	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE)},
		{ "end_level",                (AFUNPTR)PintoolControl::end_level,                0 IF_COMMA_PIN_LOCKED(TRUE)  	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE) },
		{ "add_approx",               (AFUNPTR)PintoolControl::add_approx,               6 IF_COMMA_PIN_LOCKED(TRUE)  	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE) },
		{ "remove_approx",            (AFUNPTR)PintoolControl::remove_approx,            3 IF_COMMA_PIN_LOCKED(TRUE)  	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE) },
		{ "next_period",              (AFUNPTR)PintoolControl::next_period,              2 IF_COMMA_PIN_LOCKED(FALSE) 	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE) },
		{ "enable_global_injection",  (AFUNPTR)PintoolControl::enable_global_injection,  0 IF_COMMA_PIN_LOCKED(TRUE)  	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE) },
		{ "disable_global_injection", (AFUNPTR)PintoolControl::disable_global_injection, 0 IF_COMMA_PIN_LOCKED(TRUE)  	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE) },
	#if NARROW_ACCESS_INSTRUMENTATION
		{ "disable_access_instrumentation", (AFUNPTR)PintoolControl::disable_access_instrumentation, 0 IF_COMMA_PIN_LOCKED(FALSE)	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(FALSE) },
		{ "enable_access_instrumentation",  nullptr,                                                 0 IF_COMMA_PIN_LOCKED(FALSE)	IF_COMMA_NARROW_ACCESS_INSTRUMENTATION(TRUE)  },
	#endif
	};

	static VOID RecordMarkerRange(const RTN rtn) {
		const ADDRINT start = RTN_Address(rtn);
		const USIZE   size  = RTN_Size(rtn);
		if (size > 0) {
			g_markerRanges.push_back({start, start + size});
		}
	}

	static BOOL IsInMarkerRoutine(const ADDRINT addr) {
		for (const MarkerRange& r : g_markerRanges) {
			if (addr >= r.start && addr < r.end) {
				return TRUE;
			}
		}
		return FALSE;
	}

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

		// Record both real markers and PLT stubs so Trace skips their BBLs/calls
		RecordMarkerRange(rtn);

		if (isPlt) {
			return;
		}

		const std::string funcName = undecorated.substr(kMarkerNamespaceLen);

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

			SET_ACCESS_INSTRUMENTATION_STATUS(NARROW_ACCESS_INSTRUMENTATION && hook.enableAccess)
	
			return;
		}
	}

	/* ===================================================================== */
	/* Memory Access Instrumentatoin									   	 */
	/* ===================================================================== */

	// Is called for every instruction and instruments reads and writes

	ADDRINT PIN_FAST_ANALYSIS_CALL IsInTargetRange(
		const ADDRINT ea 
		IF_COMMA_CAUTIOUS_RANGE_CHECK(const UINT32 size)) 
	{
		#if !CAUTIOUS_RANGE_CHECK
			return (ea - PintoolControl::g_minimum_address) < PintoolControl::g_span;
		#else
			return (ea < PintoolControl::g_maximum_address) & ((ea + size) > PintoolControl::g_minimum_address);
		#endif
	}

	// Batched BBL total-byte updates (called at most once per BBL)
	VOID PIN_FAST_ANALYSIS_CALL AddBblRead(IF_PIN_LOCKED_COMMA(const THREADID tid) const UINT32 readBytes)	{
		AccessHandler::AddTotalReadBytes(IF_PIN_LOCKED_COMMA(tid) readBytes);
	}

	VOID PIN_FAST_ANALYSIS_CALL AddBblWrite(IF_PIN_LOCKED_COMMA(const THREADID tid) const UINT32 writeBytes)	{
		AccessHandler::AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(tid) writeBytes);
	}

	[[gnu::optimize("no-tree-slp-vectorize")]]
	VOID PIN_FAST_ANALYSIS_CALL AddBblBoth(IF_PIN_LOCKED_COMMA(const THREADID tid) const UINT32 readBytes, const UINT32 writeBytes)	{
		AccessHandler::AddTotalReadBytes(IF_PIN_LOCKED_COMMA(tid) readBytes);
		AccessHandler::AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(tid) writeBytes);
	}

	// Fallback only for predicated / variable-size instructions
	ADDRINT PIN_FAST_ANALYSIS_CALL CheckAndCountReadPred(
		IF_PIN_LOCKED_COMMA(const THREADID tid)
		const ADDRINT ea, 
		const UINT32 size, 
		const BOOL executing)
	{
		const UINT32 mask = -static_cast<UINT32>(executing != 0);
		AccessHandler::AddTotalReadBytes(IF_PIN_LOCKED_COMMA(tid) (size & mask));
		
		#if !CAUTIOUS_RANGE_CHECK
			return (ea - PintoolControl::g_minimum_address) < PintoolControl::g_span;
		#else
			return (ea < PintoolControl::g_maximum_address) & ((ea + size) > PintoolControl::g_minimum_address);
		#endif
	}

	ADDRINT PIN_FAST_ANALYSIS_CALL CheckAndCountWritePred(
		IF_PIN_LOCKED_COMMA(const THREADID tid)
		const ADDRINT ea, 
		const UINT32 size, 
		const BOOL executing)
	{
		const UINT32 mask = -static_cast<UINT32>(executing != 0);
		AccessHandler::AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(tid) (size & mask));
		
		#if !CAUTIOUS_RANGE_CHECK
			return (ea - PintoolControl::g_minimum_address) < PintoolControl::g_span;
		#else
			return (ea < PintoolControl::g_maximum_address) & ((ea + size) > PintoolControl::g_minimum_address);
		#endif
	}

	VOID Trace(TRACE trace, VOID* v) {
		ASSERT_ACCESS_INSTRUMENTATION_ACTIVE()

		const bool skipNonHeap = g_skipNonHeapChecks /*&& ENABLE_SKIP_NON_HEAP_RANGE_CHECKS*/;

		for (BBL bbl = TRACE_BblHead(trace); BBL_Valid(bbl); bbl = BBL_Next(bbl)) {
			if (IsInMarkerRoutine(BBL_Address(bbl))) {
				continue;
			}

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

				// Iterate over each memory operand of the instruction.
				for (UINT32 memOp = 0; memOp < memOperands; ++memOp) {
					const BOOL isRead  = INS_MemoryOperandIsRead(ins, memOp);
					const BOOL isWrite = INS_MemoryOperandIsWritten(ins, memOp);
					if (!isRead && !isWrite) continue;

					if (isScattered) {
						const UINT32 op = INS_MemoryOperandIndexToOperandIndex(ins, memOp);
						if (isRead) {
							INS_InsertPredicatedCall(
								ins, IPOINT_BEFORE, (AFUNPTR)AccessHandler::HandleMemoryReadScattered,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MULTI_ELEMENT_OPERAND, op,
								IARG_END);
						}
						if (isWrite) {
							INS_InsertPredicatedCall(
								ins, IPOINT_BEFORE, (AFUNPTR)AccessHandler::HandleMemoryWriteScattered,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MULTI_ELEMENT_OPERAND, op,
								IARG_END);
						}
						continue;
					}

					const UINT32 staticSize = static_cast<UINT32>(INS_MemoryOperandSize(ins, memOp));
					const BOOL   canBatch   = (!isPredicated && staticSize > 0);
					const BOOL   isSimd     = (INS_MemoryOperandElementCount(ins, memOp) > 1);

					bool skipRangeCheck = false;
					if (skipNonHeap) {
						const UINT32 opIdx = INS_MemoryOperandIndexToOperandIndex(ins, memOp);
						const REG baseReg  = INS_OperandMemoryBaseReg(ins, opIdx);

						// Per-operand filter: e.g., indirect `call *(%rax)` keeps the (%rax) read
						// instrumented while skipping only the return-address push to (%rsp).
						const bool isCallStackWrite = isWrite && !isRead && INS_IsCall(ins);
						const bool isRetStackRead   = isRead && !isWrite && INS_IsRet(ins);
						const bool isStackOrRip     = (baseReg == REG_STACK_PTR || baseReg == REG_INST_PTR);

						skipRangeCheck = isCallStackWrite || isRetStackRead || isStackOrRip;
					}

					if (isRead) {
						if (canBatch) {
							bblReadBytes += staticSize;
							if (!skipRangeCheck) {
								const AFUNPTR thenFn = isSimd
									? (AFUNPTR)AccessHandler::HandleMemoryReadSIMD
									: (AFUNPTR)AccessHandler::HandleMemoryRead;

								INS_InsertIfPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)IsInTargetRange,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_EA, memOp,
								#if CAUTIOUS_RANGE_CHECK
									IARG_UINT32, staticSize,
								#endif
									IARG_END);

								INS_InsertThenCall(
									ins, IPOINT_BEFORE, thenFn,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_MEMORYOP_EA, memOp,
									IARG_UINT32, staticSize,
									IARG_END);
							}
						} else if (skipRangeCheck) {
							if (staticSize > 0) {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblRead,
									IARG_FAST_ANALYSIS_CALL,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_UINT32, staticSize,
									IARG_END);
							} else {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblRead,
									IARG_FAST_ANALYSIS_CALL,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_MEMORYOP_SIZE, memOp,
									IARG_END);
							}
						} else {
							const AFUNPTR thenFn = isSimd
								? (AFUNPTR)AccessHandler::HandleMemoryReadSIMD
								: (AFUNPTR)AccessHandler::HandleMemoryRead;

							INS_InsertIfPredicatedCall(
								ins, IPOINT_BEFORE, (AFUNPTR)CheckAndCountReadPred,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_MEMORYOP_SIZE, memOp,
								IARG_EXECUTING,
								IARG_END);

							INS_InsertThenCall(
								ins, IPOINT_BEFORE, thenFn,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_MEMORYOP_SIZE, memOp,
								IARG_END);
						}
					}

					// Note that in some architectures a single memory operand can be
					// both read and written (for instance incl (%eax) on IA-32).
					// In that case we instrument it once for read and once for write.
					if (isWrite) {
						if (canBatch) {
							bblWriteBytes += staticSize;
							if (!skipRangeCheck) {
								const AFUNPTR thenFn = isSimd
									? (AFUNPTR)AccessHandler::HandleMemoryWriteSIMD
									: (AFUNPTR)AccessHandler::HandleMemoryWrite;

								INS_InsertIfPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)IsInTargetRange,
									IARG_FAST_ANALYSIS_CALL,
									IARG_MEMORYOP_EA, memOp,
								#if CAUTIOUS_RANGE_CHECK
									IARG_UINT32, staticSize,
								#endif
									IARG_END);

								INS_InsertThenCall(
									ins, IPOINT_BEFORE, thenFn,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_MEMORYOP_EA, memOp,
									IARG_UINT32, staticSize,
									IARG_END);
							}
						} else if (skipRangeCheck) {
							if (staticSize > 0) {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblWrite,
									IARG_FAST_ANALYSIS_CALL,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_UINT32, staticSize,
									IARG_END);
							} else {
								INS_InsertPredicatedCall(
									ins, IPOINT_BEFORE, (AFUNPTR)AddBblWrite,
									IARG_FAST_ANALYSIS_CALL,
									IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
									IARG_MEMORYOP_SIZE, memOp,
									IARG_END);
							}
						} else {
							const AFUNPTR thenFn = isSimd
								? (AFUNPTR)AccessHandler::HandleMemoryWriteSIMD
								: (AFUNPTR)AccessHandler::HandleMemoryWrite;

							INS_InsertIfPredicatedCall(
								ins, IPOINT_BEFORE, (AFUNPTR)CheckAndCountWritePred,
								IARG_FAST_ANALYSIS_CALL,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_MEMORYOP_SIZE, memOp,
								IARG_EXECUTING,
								IARG_END);

							INS_InsertThenCall(
								ins, IPOINT_BEFORE, thenFn,
								IF_PIN_LOCKED_COMMA(IARG_THREAD_ID)
								IARG_MEMORYOP_EA, memOp,
								IARG_MEMORYOP_SIZE, memOp,
								IARG_END);
						}
					}
				}
			}

			// Batched total-byte update for all non-predicated fixed-size ops in this BBL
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

namespace PintoolOutput {
	std::ofstream accessLog;
	std::ofstream energyConsumptionLog;

	void PrintEnabledOrDisabled(const char* const message, const bool enabled) {
		std::cout << "\t" << message << ": ";
		if (enabled) {
			std::cout << "Enabled";
		} else {
			std::cout << "Disabled";
		}
		std::cout << std::endl;
	}

	void PrintPintoolConfiguration() {
		std::cout << std::string(50, '#') << std::endl;

		std::cout << "APPROXSS CONFIGURATIONS:" << std::endl;
		std::cout << "\tFault Injector: " <<
		#if DISTANCE_BASED_FAULT_INJECTOR
			"Distance-Based"
		#elif GRANULAR_FAULT_INJECTOR
			"Granular"
		#else
			"Default"
		#endif
		<< std::endl;

		std::cout << "\tApproximate Buffer Term: " <<
		#if SHORT_TERM_BUFFER
			"Short"
		#else
			"Long"
		#endif
		<< std::endl;

		PintoolOutput::PrintEnabledOrDisabled("Passive Injection", ENABLE_PASSIVE_INJECTION);
		PintoolOutput::PrintEnabledOrDisabled("Multiple Active Buffers", MULTIPLE_ACTIVE_BUFFERS);
		PintoolOutput::PrintEnabledOrDisabled("Multiple BER Configuration", MULTIPLE_BER_CONFIGURATION);
		PintoolOutput::PrintEnabledOrDisabled("Multiple BER Element", MULTIPLE_BER_ELEMENT);
		PintoolOutput::PrintEnabledOrDisabled("Fault Logging", LOG_FAULTS);
		PintoolOutput::PrintEnabledOrDisabled("Narrow Access Instrumentation", NARROW_ACCESS_INSTRUMENTATION);
		PintoolOutput::PrintEnabledOrDisabled("Overcharge BERs", OVERCHARGE_FLIP_BACK);
		PintoolOutput::PrintEnabledOrDisabled("Overcharge flip-back", OVERCHARGE_FLIP_BACK);
		PintoolOutput::PrintEnabledOrDisabled("Least significant bits dropping", LSB_DROPPING);
		PintoolOutput::PrintEnabledOrDisabled("Multithreading support: shared buffer list, thread-level control", PIN_LOCKED);

		std::cout << std::string(50, '#') << std::endl;
	}

	void DeleteDataEstructures() { 
		#if PIN_LOCKED
			PintoolControl::threadControlMap.clear();
		#endif

		//PintoolControl::g_mainThreadControl.clear();
		PintoolControl::g_generalBuffers.clear();
		TargetInstrumentation::g_markerRanges.clear();
		g_injectorConfigurations.clear();
	}

	std::string GenerateTimeDependentFileName(const std::string& suffix) {
		const std::time_t currentTime = std::time(nullptr);
		std::stringstream outputFilenameStream;
		outputFilenameStream << "ApproxSSOutputLog_" << std::put_time(std::localtime(&currentTime), "%Y:%m:%d:%H:%M:%S") << ':' << getpid() << '_' << suffix;
		return outputFilenameStream.str();
	}

	void CreateOutputLog(std::ofstream& outputFile, std::string outputFilename, const std::string& suffix) {
		if (outputFilename.empty()) {
			outputFilename = PintoolOutput::GenerateTimeDependentFileName(suffix);
		} else {
			if (outputFilename.back() == '/') {
				outputFilename += PintoolOutput::GenerateTimeDependentFileName(suffix);
			}
		}
		
		outputFile.open(outputFilename, std::ofstream::trunc);

		if (!outputFile) {
			std::cerr << "ApproxSS Error: Unable to create output file: \"" << outputFilename + "\"." << std::endl;
			PIN_ExitProcess(EXIT_FAILURE);
		}
	}

	VOID WriteDownLayeredAccesses(std::ofstream& outputLog, const LayeredAccess& layeredAccess, const std::string& header) {
		outputLog << '\n' << header << " {" << std::endl;
		outputLog << "\tSoftware Implementation Read/Written Bytes By Level {" << std::endl;
		AccessCounter totalCounter{0};
		totalCounter.fill(0);
		for (const auto& [hash, layerInfo] : layeredAccess) {
			const AccessCounter& accessLayer = layerInfo.first;
			const std::vector<int64_t>& layerLevels = layerInfo.second;

			const bool all_zeros = std::all_of(std::begin(accessLayer), std::end(accessLayer), [](const int i){ return i == 0;});

			if (all_zeros) {
				continue;
			}

			outputLog << "\t\t" << StringifyLevels(layerLevels) << ": " << accessLayer[AccessTypes::Read] << " / " << accessLayer[AccessTypes::Write] << std::endl;

			for (size_t i = 0; i < accessLayer.size(); ++i) {
				totalCounter[i] += accessLayer[i];
			}
		}
		outputLog << "\t}\n";

		outputLog << "\n\tTotal Software Implementation Read/Written Bytes: " << totalCounter[AccessTypes::Read] << " / " << totalCounter[AccessTypes::Write] << std::endl;
		outputLog << "}\n";
	}

	VOID WriteAccessLog() {
		PintoolOutput::accessLog << "Total Injection Calls: " << g_injectionCalls << std::endl;
		
		std::array<uint64_t, ErrorCategory::Size> totalTargetInjections;
		std::fill_n(totalTargetInjections.data(), ErrorCategory::Size, 0);

		std::array<std::array<uint64_t, AccessTypes::Size>, AccessPrecision::Size> totalTargetAccessesBytes;
		std::fill_n(&(totalTargetAccessesBytes[0][0]), AccessPrecision::Size * AccessTypes::Size, 0);

		for (const auto& [_, approxBuffer] : PintoolControl::g_generalBuffers) { 
			approxBuffer->WriteAccessLogToFile(PintoolOutput::accessLog, totalTargetAccessesBytes, totalTargetInjections);
		}

		uint64_t totalAccesses = 0;
		PintoolOutput::accessLog << std::endl;
		PintoolOutput::accessLog << "Instrumented Buffers Total {" << std::endl;
		for (size_t i = 0; i < AccessPrecision::Size; ++i) {
			for (size_t j = 0; j < AccessTypes::Size; ++j) {
				PintoolOutput::accessLog << "\tTotal Software Implementation " << AccessPrecisionNames[i] << " " << AccessTypesNames[j] << " Bytes: " << totalTargetAccessesBytes[i][j] << std::endl;
				totalAccesses += totalTargetAccessesBytes[i][j];
			}
		}

		PintoolOutput::accessLog << "\tTotal Software Implementation Accessed Bytes: " << totalAccesses << std::endl;
		PintoolOutput::accessLog << "}" << std::endl;

		#if LOG_FAULTS
			uint64_t totalInjections = 0;
			PintoolOutput::accessLog << std::endl;

			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				std::string errorCat = ErrorCategoryNames[i];
				//StringHandling::toLower(errorCat);

				PintoolOutput::accessLog << "Total " << errorCat << " Errors Injected: " << totalTargetInjections[i] << std::endl;
				totalInjections += totalTargetInjections[i];
			}

			PintoolOutput::accessLog << "Total Errors Injected: " << (totalInjections) << std::endl;
		#endif

		WriteDownLayeredAccesses(PintoolOutput::accessLog, g_layeredAccesses, "Overall Application Layered Access");

		#if BUFFERS_LAYERED_COUNTER
			WriteDownLayeredAccesses(PintoolOutput::accessLog, g_buffersLayeredAccesses, "Instrumented Buffers Layered Access");
		#endif

		PintoolOutput::accessLog.close();
	}

	VOID WriteEnergyLog() {
		std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> totalTargetEnergy;
		std::fill_n(totalTargetEnergy.data()->data(), ConsumptionType::Size * ErrorCategory::Size, 0);

		//PintoolOutput::energyConsumptionLog.setf(std::ios::fixed);
		//PintoolOutput::energyConsumptionLog.precision(2);

		for (const auto& [_, approxBuffer] : PintoolControl::g_generalBuffers) { 
			const int64_t configurationId = approxBuffer->GetConfigurationId();
			const ConsumptionProfileMap::const_iterator profileIt = g_consumptionProfiles.find(configurationId);

			if (profileIt == g_consumptionProfiles.cend()) {
				std::cerr << "ApproxSS Error: somehow, Consumption Profile not informed." << std::endl;
				PIN_ExitProcess(EXIT_FAILURE);
			}

			const ConsumptionProfile& respectiveConsumptionProfile = *(profileIt->second.get());

			approxBuffer->WriteEnergyLogToFile(PintoolOutput::energyConsumptionLog, totalTargetEnergy, respectiveConsumptionProfile);
		}

		PintoolOutput::energyConsumptionLog << std::endl << "Target Application Total Energy Consumption {" << std::endl;
		WriteEnergyConsumptionToLogFile(PintoolOutput::energyConsumptionLog, totalTargetEnergy, false, false, "	");
		//WriteEnergyConsumptionSavingsToLogFile(PintoolOutput::energyConsumptionLog, totalTargetEnergy, false, false, "	");
		PintoolOutput::energyConsumptionLog << "}" << std::endl;

		PintoolOutput::accessLog.close();
	}

	VOID Fini(const INT32 code, VOID* v) {
		StoreAccessLayer(g_layeredAccesses, g_accessCounter, g_levels, g_sequenceHash);
		#if BUFFERS_LAYERED_COUNTER
			StoreAccessLayer(g_buffersLayeredAccesses, g_buffersAccessCounter, g_levels, g_sequenceHash);
		#endif
		g_levels.pop_back();

		std::cout << "\nFinal Level: " << PintoolControl::g_mainThreadControl.m_level << std::endl; //" - "; //TODO: do this per thread later!!!
		/*for (const auto& l : levels) {
			std::cout << " " << l << ";";
		} */
		std::cout << std::endl;

		std::cout << "ApproxSS Fini: " << PintoolControl::g_mainThreadControl.HowManyActiveBuffers() << " buffer(s) still active at Fini." << std::endl;

		if (PintoolControl::g_mainThreadControl.HasActiveBuffer()) {
			PintoolControl::g_mainThreadControl.PrintStillActiveBuffers();
		}

		#if PIN_LOCKED
			for (const auto& [_, tdata] : PintoolControl::threadControlMap) {
				tdata->~ThreadControl();
			}
		#else
			//PintoolControl::g_mainThreadControl.~ThreadControl();
		#endif

		PintoolOutput::WriteAccessLog();

		if (!g_consumptionProfiles.empty()) {
			PintoolOutput::WriteEnergyLog();
		}

		PintoolOutput::DeleteDataEstructures();
	}
}

/* ==================================================================== */
/* Print Help Message													*/
/* ==================================================================== */
   
INT32 Usage() {
	PIN_ERROR("This ApproxSS injects memory faults at addresses registered by calling add_approx()\n" 
			  + KNOB_BASE::StringKnobSummary() + "\n");
	return -1;
}

/* ==================================================================== */
/* Commandline Switches 												*/
/* ==================================================================== */

KNOB<std::string> 	InjectorConfigurationFile(	KNOB_MODE_WRITEONCE, "pintool", "cfg", 	"", "specify the error injector configuration file");
KNOB<std::string> 	EnergyProfileFile(			KNOB_MODE_WRITEONCE, "pintool", "pfl", 	"", "specify the energy consumption profile");
KNOB<std::string> 	AccessOutputFile(			KNOB_MODE_WRITEONCE, "pintool", "aof", 	"", "specify the memory access output log");
KNOB<std::string> 	EnergyConsumptionOutputFile(KNOB_MODE_WRITEONCE, "pintool", "cof", 	"", "specify the energy consumpion output log");
KNOB<UINT32>	 	RNGSeed(					KNOB_MODE_WRITEONCE, "pintool", "seed", decstr(std::numeric_limits<UINT32>::max()), "specify the initial (pseudo)random number generation seed (unsigned int)");
KNOB<BOOL> 		  	KnobSkipNonHeapChecks(		KNOB_MODE_WRITEONCE, "pintool", "skip_non_heap_checks", "0", "Skip target-range instrumentation on stack (RSP) and RIP-relative operands (keeps byte counts exact)");


/* ==================================================================== */
/* Main																	*/
/* ==================================================================== */

int main(const int argc, char* argv[]) {
	// Initialize symbol table code, needed for rtn instrumentation

	PIN_InitSymbols();
	if (PIN_Init(argc, argv)) return Usage();

	// Initialize ApproxSS access tracking structures
	g_levels.push_back(-1);
	g_sequenceHash = HashValue(g_levels.back());

	// Etc
	srand((unsigned)getpid() * (unsigned)time(0));

	const uint64_t starting_seed = (RNGSeed.Value() == std::numeric_limits<UINT32>::max()) ? std::random_device{}() : RNGSeed.Value();

	TargetInstrumentation::g_skipNonHeapChecks = KnobSkipNonHeapChecks.Value();

	std::cout << std::string(50, '#') << std::endl;
	std::cout << "ApproxSS initial seed: " << starting_seed << std::endl;
	
	FaultInjector::generator[0] = std::default_random_engine{static_cast<uint32_t>(starting_seed)}; //TODO: fix this?
	
	std::uniform_int_distribution<unsigned int> dist(std::numeric_limits<unsigned int>::min(), std::numeric_limits<unsigned int>::max());

	for (size_t i = 1; i < FaultInjector::genSize; ++i) {
		FaultInjector::generator[i] = std::default_random_engine{dist(FaultInjector::generator[0])};
	}

	CustomInjector::FastRng64::SeedFastRng(starting_seed);

	PintoolOutput::PrintPintoolConfiguration();
	PintoolInput::ProcessInjectorConfiguration(InjectorConfigurationFile.Value());
	PintoolOutput::CreateOutputLog(PintoolOutput::accessLog, AccessOutputFile.Value(), "access.log");

	PintoolInput::ProcessEnergyProfile(EnergyProfileFile.Value());

	if (!g_consumptionProfiles.empty()) {
		PintoolOutput::CreateOutputLog(PintoolOutput::energyConsumptionLog, EnergyConsumptionOutputFile.Value(), "energyConsumpion.log");
	}

	// Register Routine to be called to instrument rtn
	RTN_AddInstrumentFunction(TargetInstrumentation::Routine, nullptr);

	// Obtain a key for TLS storage.
	#if PIN_LOCKED
		g_tlsKey = PIN_CreateThreadDataKey(nullptr);
		if (g_tlsKey == INVALID_TLS_KEY)    {
			std::cerr << "Pin Error: number of already allocated keys reached the MAX_CLIENT_TLS_KEYS limit" << std::endl;
			PIN_ExitProcess(EXIT_FAILURE);
		}

		// Register ThreadStart to be called when a thread starts.
		PIN_AddThreadStartFunction(PintoolControl::ThreadStart, nullptr);
	
		// Register Fini to be called when thread exits.
		PIN_AddThreadFiniFunction(PintoolControl::ThreadFini, nullptr);
	#endif

	//INS_AddInstrumentFunction(TargetInstrumentation::Instruction, nullptr);
	TRACE_AddInstrumentFunction(TargetInstrumentation::Trace, nullptr);

	PIN_AddFiniFunction(PintoolOutput::Fini, nullptr);

	// Never returns
	PIN_StartProgram();
	
	return 0;
}
