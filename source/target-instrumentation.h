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
    extern bool g_disableALLWriteInstrumentation;
    extern REG g_versionReg;

	VOID Routine(const RTN rtn, VOID* v);
	VOID Trace(TRACE trace, VOID* v);

    struct TargetRangeSlot {
        ADDRINT base = 0;
        #if CAUTIOUS_RANGE_CHECK
            ADDRINT end  = 0;   // half-open [base, end); empty slot is {0, 0}
        #else
            ADDRINT span = 0;   // half-open [base, base + span); empty slot has span == 0
        #endif
    };

    struct alignas(64) TargetBounds {
        TargetRangeSlot slots[TARGET_RANGE_SLOTS]{};
    };

    inline TargetBounds g_targetBounds;

    namespace detail {
        #if CAUTIOUS_RANGE_CHECK
            template <size_t... Is>
            [[gnu::always_inline]] static inline ADDRINT IsInTargetRangeUnrolled(
                const ADDRINT accessedAddress,
                const ADDRINT accessEnd,
                std::index_sequence<Is...>) noexcept
            {
                // Half-open overlap: [ea, accessEnd) intersects [base, end)
                // iff (ea < end) && (base < accessEnd). Empty slot {0, 0} always yields 0.
                return ((static_cast<ADDRINT>(accessedAddress < g_targetBounds.slots[Is].end) &
                        static_cast<ADDRINT>(g_targetBounds.slots[Is].base < accessEnd)) | ...);
            }
        #else
            template <size_t... Is>
            [[gnu::always_inline]] static inline ADDRINT IsInTargetRangeUnrolled(
                const ADDRINT accessedAddress,
                std::index_sequence<Is...>) noexcept
            {
                return (static_cast<ADDRINT>(
                    (accessedAddress - g_targetBounds.slots[Is].base) < g_targetBounds.slots[Is].span
                ) | ...);
            }
        #endif

        template <size_t... Is>
        [[gnu::always_inline]] static inline ADDRINT CheckTargetRangeUnrolled(
            const ADDRINT ea,
            #if CAUTIOUS_RANGE_CHECK
                const ADDRINT eaEnd,
            #endif
            std::index_sequence<Is...>) noexcept
        {
            #if !CAUTIOUS_RANGE_CHECK
                return (static_cast<ADDRINT>(
                    (ea - g_targetBounds.slots[Is].base) < g_targetBounds.slots[Is].span
                ) | ...);
            #else
                return ((static_cast<ADDRINT>(ea < g_targetBounds.slots[Is].end) &
                        static_cast<ADDRINT>(g_targetBounds.slots[Is].base < eaEnd)) | ...);
            #endif
        }
    } // namespace detail

    #if CAUTIOUS_RANGE_CHECK
        ineline ADDRINT PIN_FAST_ANALYSIS_CALL IsInTargetRange(const ADDRINT accessedAddress, const UINT32 accessSize) {
            const ADDRINT accessEnd = accessedAddress + static_cast<ADDRINT>(accessSize);
            const ADDRINT overlaps  = detail::IsInTargetRangeUnrolled(
                accessedAddress,
                accessEnd,
                std::make_index_sequence<TARGET_RANGE_SLOTS>{});
            return overlaps & static_cast<ADDRINT>(accessSize != 0);
        }
    #else
        inline ADDRINT PIN_FAST_ANALYSIS_CALL IsInTargetRange(const ADDRINT accessedAddress) {
            return detail::IsInTargetRangeUnrolled(
                accessedAddress,
                std::make_index_sequence<TARGET_RANGE_SLOTS>{});
        }
    #endif

    [[gnu::always_inline]] static inline ADDRINT CheckTargetRangeInline(
        const ADDRINT ea
        #if CAUTIOUS_RANGE_CHECK
            , const UINT32 size
        #endif
    ) noexcept {
        #if !CAUTIOUS_RANGE_CHECK
            return detail::CheckTargetRangeUnrolled(
                ea, std::make_index_sequence<TARGET_RANGE_SLOTS>{});
        #else
            const ADDRINT overlaps = detail::CheckTargetRangeUnrolled(
                ea, ea + static_cast<ADDRINT>(size), std::make_index_sequence<TARGET_RANGE_SLOTS>{});
            return overlaps & static_cast<ADDRINT>(size != 0);
        #endif
    }

    static inline TargetRangeSlot MakeTargetSlot(const ADDRINT start, const ADDRINT end) noexcept {
        if (end <= start) {
            return TargetRangeSlot{ 0, 0 };
        }
        #if CAUTIOUS_RANGE_CHECK
            return TargetRangeSlot{ start, end };
        #else
            return TargetRangeSlot{ start, end - start };
        #endif
    }

    // Half-open [start, end): adapt field/getter names to your EntryRange definition
    static inline void RangeToStartEnd(const EntryRange& r, ADDRINT& start, ADDRINT& end) noexcept {
        start = r.Start();
        end   = r.End();
    }

    inline void UpdateTargetBounds(const ThreadControl& mainThread) noexcept {
        TargetBounds next{};

        #if MULTIPLE_ACTIVE_BUFFERS
            const auto& bufs = mainThread.m_activeBuffers;
            const size_t n   = bufs.size();

            #if VECTOR_LOOKUP
                if (__builtin_expect(n <= TARGET_RANGE_SLOTS, 1)) {
                    size_t out = 0;
                    for (size_t i = 0; i < n; ++i) {
                        ADDRINT b, e;
                        RangeToStartEnd(bufs[i].range, b, e);
                        if (e > b) {
                            next.slots[out++] = MakeTargetSlot(b, e);
                        }
                    }
                    g_targetBounds = next;
                    return;
                }

                ADDRINT minBase = ~static_cast<ADDRINT>(0);
                ADDRINT maxEnd  = 0;
                for (const ActiveBufferEntry& entry : bufs) {
                    ADDRINT b, e;
                    RangeToStartEnd(entry.range, b, e);
                    if (e <= b) {
                        continue;
                    }
                    if (b < minBase) {
                        minBase = b;
                    }
                    if (e > maxEnd) {
                        maxEnd = e;
                    }
                }
                if (minBase < maxEnd) {
                    next.slots[0] = MakeTargetSlot(minBase, maxEnd);
                }
            #else
                if (__builtin_expect(n <= TARGET_RANGE_SLOTS, 1)) {
                    size_t out = 0;
                    for (const auto& kv : bufs) {
                        const ADDRINT b = kv.second->GetInitialAddress();
                        const ADDRINT e = b + kv.second->GetSizeInBytes();
                        if (e > b) {
                            next.slots[out++] = MakeTargetSlot(b, e);
                        }
                    }
                    g_targetBounds = next;
                    return;
                }

                ADDRINT minBase = ~static_cast<ADDRINT>(0);
                ADDRINT maxEnd  = 0;
                for (const auto& kv : bufs) {
                    const ADDRINT b = kv.second->GetInitialAddress();
                    const ADDRINT e = b + kv.second->GetSizeInBytes();
                    if (e <= b) {
                        continue;
                    }
                    if (b < minBase) {
                        minBase = b;
                    }
                    if (e > maxEnd) {
                        maxEnd = e;
                    }
                }
                if (minBase < maxEnd) {
                    next.slots[0] = MakeTargetSlot(minBase, maxEnd);
                }
            #endif
        #else
            BufferInterface* const b = mainThread.m_activeBuffer;
            if (b != nullptr) {
                const ADDRINT start = b->GetInitialAddress();
                const ADDRINT end   = start + b->GetSizeInBytes();
                if (end > start) {
                    next.slots[0] = MakeTargetSlot(start, end);
                }
            }
        #endif

        g_targetBounds = next;
    }
}

#if ENABLE_FAST_READ_SKIP
    namespace FastReadSkip {

        static constexpr size_t kFastReadSlots = 2; // Try 2 first; drop to 1 if Pin still won't inline
        static constexpr uint64_t kPreciseRefillWatermark = 64; // max SIMD access width in bytes //TODO: recheck this!!!!

        struct HotSlot {
            ADDRINT  base   = 0;
            ADDRINT  span   = 0; // 0 when disarmed
            uint64_t budget = 0; // remaining skip budget in bytes
        };

        struct SlotMeta {
            BufferInterface* buffer = nullptr;
            uint64_t startBytes     = 0;
            uint32_t dataSizeShift  = 0;
            bool     isPrecise      = false;
        };

        alignas(64) inline HotSlot g_hot[kFastReadSlots];
        inline SlotMeta            g_meta[kFastReadSlots];
        inline size_t              g_nextVictim = 0;

        template <UINT32 AccessSize>
        inline ADDRINT PIN_FAST_ANALYSIS_CALL CheckOrFastSkipReadSIMD(const ADDRINT ea) {
            static_assert(AccessSize >= 8 && (AccessSize & (AccessSize - 1)) == 0);

            ADDRINT anyHit = 0;
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                HotSlot& slot = g_hot[i];
                const ADDRINT off = ea - slot.base;
                #if CAUTIOUS_RANGE_CHECK
                    const ADDRINT inSlot =
                        (off < slot.span) &
                        ((off + (AccessSize - 1)) < slot.span);
                #else
                    const ADDRINT inSlot = off < slot.span;
                #endif
                const ADDRINT hit = inSlot & (slot.budget >= AccessSize);
                slot.budget -= hit * AccessSize; // compiles to shift + sub (zero branches)
                anyHit |= hit;
            }

            const ADDRINT inTarget = (TargetInstrumentation::IsInTargetRange(ea IF_COMMA_CAUTIOUS_RANGE_CHECK(AccessSize)) != 0);

            return inTarget & (anyHit ^ 1);
        }

        inline bool HasArmedSlot(const BufferInterface* const owner) {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == owner && g_hot[i].span != 0) {
                    return true;
                }
            }
            return false;
        }

        inline void SyncAndDisarmSlot(const size_t idx) {
            BufferInterface* const buf = g_meta[idx].buffer;
            if (buf == nullptr) {
                return;
            }

            const uint64_t consumedBytes = g_meta[idx].startBytes - g_hot[idx].budget;
            const uint32_t shift         = g_meta[idx].dataSizeShift;

            // 1. Disarm first
            g_hot[idx].span       = 0;
            g_hot[idx].budget     = 0;
            g_meta[idx].buffer    = nullptr;
            g_meta[idx].isPrecise = false;

            if (consumedBytes > 0) {
                AccessHandler::CommitFastReadSkip(buf, consumedBytes, consumedBytes >> shift);
            }
        }

        // unconditional disarm, use before retiring/destroying a specific buffer
        inline void SyncAndDisarmBuffer(const BufferInterface* const target) {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == target) {
                    SyncAndDisarmSlot(i);
                }
            }
        }

        // Fast access-time sync (use in AccessHandler::CheckAndForward):
        // - Always flushes & disarms approximate buffers (exact RNG / dirty state)
        // - Leaves PreciseBuffer armed across scalar/write hits unless its 1 GiB budget is nearly spent
        inline void SyncAndDisarmForAccess(const BufferInterface* const buf) {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == buf) {
                    if (!g_meta[i].isPrecise || g_hot[i].budget < kPreciseRefillWatermark) {
                        SyncAndDisarmSlot(i);
                    }
                    return;
                }
            }
        }

        inline void SyncAndDisarmAll() {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                SyncAndDisarmSlot(i);
            }
        }

        inline void ArmSlot(
            BufferInterface* const buf,
            const ADDRINT  base,
            const ADDRINT  span,
            const uint64_t elementsAvailable,
            const uint32_t dataSizeShift,
            const bool     isPrecise = false)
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
            g_hot[idx]  = { base, span, budgetBytes };
            g_meta[idx] = { buf, budgetBytes, dataSizeShift, isPrecise };
        }

    } // namespace FastReadSkip
#endif

#endif /*TARGET_INSTRUMENTATION_H*/