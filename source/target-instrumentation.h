#ifndef TARGET_INSTRUMENTATION_H
#define TARGET_INSTRUMENTATION_H

#include "pin.H"
#include "compiling-options.h"
#include "pintool-control.h"
#include "access-handler.h"

namespace TargetInstrumentation {
	extern bool g_skipNonHeapChecks;
	extern bool g_disableOverallMemCount;
	extern bool g_disableTargetMemCount;
    extern REG g_versionReg;

	VOID Routine(const RTN rtn, VOID* v);
	VOID Trace(TRACE trace, VOID* v);

    inline ADDRINT PIN_FAST_ANALYSIS_CALL IsInTargetRange(const ADDRINT ea IF_COMMA_CAUTIOUS_RANGE_CHECK(const UINT32 size)) {
		#if !CAUTIOUS_RANGE_CHECK
			return (ea - PintoolControl::g_targetBounds.minimum_address) < PintoolControl::g_targetBounds.span;
		#else
			return (ea < PintoolControl::g_targetBounds.maximum_address) & ((ea + size) > PintoolControl::g_targetBounds.minimum_address);
		#endif
	}
}

#if ENABLE_FAST_READ_SKIP
    namespace FastReadSkip {

        static constexpr size_t kFastReadSlots = 2;

        struct HotSlot {
            ADDRINT  base      = 0;
            ADDRINT  span      = 0; // 0 when disarmed
            ADDRINT  dirtyLow  = 0;
            ADDRINT  dirtySpan = 0; // 0 when clean
            uint64_t budget    = 0; // remaining skip budget in bytes
        };

        struct SlotMeta {
            ApproximateBufferArrayRecord* buffer = nullptr;
            uint64_t startBytes    = 0;
            uint32_t dataSizeShift = 0;
        };

        alignas(64) inline HotSlot  g_hot[kFastReadSlots];
        inline SlotMeta g_meta[kFastReadSlots];
        inline size_t   g_nextVictim = 0;

        // Branch-free, Pin-inlinable If callback for SIMD loads with power-of-2 size >= 8.
        // Uses single-comparison unsigned range checks so GCC emits zero conditional jumps.
        inline ADDRINT PIN_FAST_ANALYSIS_CALL CheckOrFastSkipReadSIMD(
                const ADDRINT ea, const UINT32 accessSize)
            {
                const ADDRINT size    = accessSize;
                const ADDRINT sizeM1  = size - 1;
                const ADDRINT eaEndM1 = ea + sizeM1;

                ADDRINT anyHit = 0;
                for (size_t i = 0; i < kFastReadSlots; ++i) {
                    HotSlot& slot = g_hot[i];
                #if CAUTIOUS_RANGE_CHECK
                    const ADDRINT inBuf =
                        ((ea - slot.base) < slot.span) &
                        ((eaEndM1 - slot.base) < slot.span);
                #else
                    const ADDRINT inBuf = (ea - slot.base) < slot.span;
                #endif
                    const ADDRINT clean = (eaEndM1 - slot.dirtyLow) >= (slot.dirtySpan + sizeM1);
                    const ADDRINT ok    = slot.budget >= size;
                    const ADDRINT hit   = inBuf & clean & ok;

                    slot.budget -= (static_cast<ADDRINT>(0) - hit) & size;
                    anyHit |= hit;
                }


            const ADDRINT inTarget = (TargetInstrumentation::IsInTargetRange(ea IF_COMMA_CAUTIOUS_RANGE_CHECK(accessSize)) != 0);
            
            return inTarget & (anyHit ^ 1);
        }

        inline void SyncAndDisarmSlot(const size_t idx) {
            ApproximateBufferArrayRecord* const buf = g_meta[idx].buffer;
            if (buf == nullptr) {
                return;
            }

            const uint64_t consumedBytes = g_meta[idx].startBytes - g_hot[idx].budget;
            const uint32_t shift         = g_meta[idx].dataSizeShift;

            g_hot[idx].span    = 0;
            g_hot[idx].budget  = 0;
            g_meta[idx].buffer = nullptr;

            if (consumedBytes > 0) {
                AccessHandler::CommitFastReadSkip(buf, consumedBytes, consumedBytes >> shift);
            }
        }

        inline void SyncAndDisarmBuffer(const BufferInterface* const buf) {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == buf) {
                    SyncAndDisarmSlot(i);
                }
            }
        }

        inline void SyncAndDisarmAll() {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                SyncAndDisarmSlot(i);
            }
        }

        inline void ArmSlot(
            ApproximateBufferArrayRecord* const buf,
            const ADDRINT  base,
            const ADDRINT  span,
            const ADDRINT  dirtyLow,
            const ADDRINT  dirtySpan,
            const uint64_t elementsAvailable,
            const uint32_t dataSizeShift)
        {
            if (span == 0 || elementsAvailable == 0) {
                return;
            }

            constexpr uint64_t kMaxArmBytes = 1ULL << 30;
            const uint64_t maxElems         = kMaxArmBytes >> dataSizeShift;
            const uint64_t clampedElems     = (elementsAvailable > maxElems) ? maxElems : elementsAvailable;
            const uint64_t budgetBytes      = clampedElems << dataSizeShift;

            size_t idx = kFastReadSlots;
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == buf) { idx = i; break; }
            }
            if (idx == kFastReadSlots) {
                for (size_t i = 0; i < kFastReadSlots; ++i) {
                    if (g_meta[i].buffer == nullptr) { idx = i; break; }
                }
            }
            if (idx == kFastReadSlots) {
                idx = g_nextVictim;
                g_nextVictim = (g_nextVictim + 1) % kFastReadSlots;
            }

            // Defensive: never keep two overlapping ranges armed simultaneously
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (i != idx && g_meta[i].buffer != nullptr &&
                    base < (g_hot[i].base + g_hot[i].span) &&
                    (base + span) > g_hot[i].base) {
                    SyncAndDisarmSlot(i);
                }
            }

            SyncAndDisarmSlot(idx);
            g_hot[idx]  = { base, span, dirtyLow, dirtySpan, budgetBytes };
            g_meta[idx] = { buf, budgetBytes, dataSizeShift };
        }

    } // namespace FastReadSkip
#endif

#endif /*TARGET_INSTRUMENTATION_H*/