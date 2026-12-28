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
        inline ADDRINT PIN_FAST_ANALYSIS_CALL IsInTargetRange(const ADDRINT accessedAddress, const UINT32 accessSize) {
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

   namespace detail {
        struct AddrRange {
            ADDRINT start;
            ADDRINT end;
        };

        static inline void PackRangesIntoSlots(AddrRange* const ranges,
                                               const size_t count,
                                               const bool alreadySorted,
                                               TargetBounds& next) noexcept {
            constexpr size_t kSlots = static_cast<size_t>(TARGET_RANGE_SLOTS);
            if (count == 0 || kSlots == 0) {
                return;
            }

            // 1. Sort by start address unless collection observed monotonic order
            if (!alreadySorted) {
                std::sort(ranges, ranges + count,
                          [](const AddrRange& a, const AddrRange& b) noexcept {
                              return a.start < b.start;
                          });
            }

            // 2. Merge overlapping or adjacent ranges into strictly disjoint intervals
            size_t merged = 0;
            for (size_t i = 1; i < count; ++i) {
                if (ranges[i].start <= ranges[merged].end) {
                    if (ranges[i].end > ranges[merged].end) {
                        ranges[merged].end = ranges[i].end;
                    }
                } else {
                    ranges[++merged] = ranges[i];
                }
            }
            const size_t mergedCount = merged + 1;

            // 3. If filtering/merging fit within TARGET_RANGE_SLOTS, emit with zero gap
            if (mergedCount <= kSlots) {
                for (size_t i = 0; i < mergedCount; ++i) {
                    next.slots[i] = MakeTargetSlot(ranges[i].start, ranges[i].end);
                }
                return;
            }

            if constexpr (kSlots <= 1) {
                if constexpr (kSlots == 1) {
                    next.slots[0] = MakeTargetSlot(ranges[0].start, ranges[mergedCount - 1].end);
                }
                return;
            }

            // 4. Leave the (kSlots - 1) largest gaps open to minimize total bridged gap
            struct GapSplit {
                ADDRINT gap;
                size_t  splitAfter; // Split between ranges[splitAfter] and ranges[splitAfter + 1]
            };

            constexpr size_t kNumSplits = (kSlots > 1) ? (kSlots - 1) : 1;
            GapSplit topGaps[kNumSplits];
            size_t heapSize = 0;

            auto minHeapCmp = [](const GapSplit& a, const GapSplit& b) noexcept {
                return a.gap > b.gap; // Smallest kept gap sits at topGaps[0]
            };

            for (size_t i = 0; i + 1 < mergedCount; ++i) {
                const ADDRINT gap = ranges[i + 1].start - ranges[i].end;
                if (heapSize < kNumSplits) {
                    topGaps[heapSize++] = GapSplit{ gap, i };
                    std::push_heap(topGaps, topGaps + heapSize, minHeapCmp);
                } else if (gap > topGaps[0].gap) {
                    std::pop_heap(topGaps, topGaps + heapSize, minHeapCmp);
                    topGaps[heapSize - 1] = GapSplit{ gap, i };
                    std::push_heap(topGaps, topGaps + heapSize, minHeapCmp);
                }
            }

            // 5. Order split indices ascending and emit disjoint, address-ordered slots
            std::sort(topGaps, topGaps + kNumSplits,
                      [](const GapSplit& a, const GapSplit& b) noexcept {
                          return a.splitAfter < b.splitAfter;
                      });

            size_t groupStart = 0;
            for (size_t s = 0; s < kNumSplits; ++s) {
                const size_t groupEnd = topGaps[s].splitAfter;
                next.slots[s] = MakeTargetSlot(ranges[groupStart].start, ranges[groupEnd].end);
                groupStart = groupEnd + 1;
            }
            next.slots[kNumSplits] = MakeTargetSlot(ranges[groupStart].start, ranges[mergedCount - 1].end);
        }
    } // namespace detail

    inline void AddTargetBoundSlot(const size_t idx, const ADDRINT b, const ADDRINT e) noexcept {
        if constexpr (TARGET_RANGE_SLOTS > 0) {
            if (__builtin_expect(e > b, 1)) {
                g_targetBounds.slots[idx] = MakeTargetSlot(b, e);
            }
        }
    }

    inline void RemoveTargetBoundSlot(const size_t idx, const size_t preSize) noexcept {
        if constexpr (TARGET_RANGE_SLOTS > 0) {
            const size_t last = preSize - 1;
            g_targetBounds.slots[idx]  = g_targetBounds.slots[last];
            g_targetBounds.slots[last] = TargetRangeSlot{};
        }
    }

    inline void UpdateTargetBounds(const ThreadControl& mainThread) noexcept {
        TargetBounds next{};

        #if MULTIPLE_ACTIVE_BUFFERS
            const auto& bufs = mainThread.m_activeBuffers;
            const size_t n   = bufs.size();

            if (__builtin_expect(n <= TARGET_RANGE_SLOTS, 1)) {
                size_t out = 0;
                #if VECTOR_LOOKUP
                    for (size_t i = 0; i < n; ++i) {
                        ADDRINT b, e;
                        RangeToStartEnd(bufs[i].range, b, e);
                        if (e > b) {
                            next.slots[out++] = MakeTargetSlot(b, e);
                        }
                    }
                #else
                    for (const auto& kv : bufs) {
                        const ADDRINT b = kv.second->initial();
                        const ADDRINT e = kv.second->final();
                        if (e > b) {
                            next.slots[out++] = MakeTargetSlot(b, e);
                        }
                    }
                #endif
                g_targetBounds = next;
                return;
            }

            constexpr size_t kSlots = static_cast<size_t>(TARGET_RANGE_SLOTS);
            if constexpr (kSlots == 0) {
                g_targetBounds = next;
                return;
            }

            //constexpr size_t kStackCap = 8; in compiling-option.h
            detail::AddrRange stackRanges[kStackCap];
            std::unique_ptr<detail::AddrRange[]> heapRanges;
            detail::AddrRange* ranges = nullptr;

            if constexpr (kSlots > 1) {
                if (n <= kStackCap) {
                    ranges = stackRanges;
                } else {
                    heapRanges.reset(new (std::nothrow) detail::AddrRange[n]);
                    ranges = heapRanges.get();
                }
            }

            size_t  count         = 0;
            bool    alreadySorted = true;
            ADDRINT prevStart     = 0;
            ADDRINT minBase       = ~static_cast<ADDRINT>(0);
            ADDRINT maxEnd        = 0;

            auto collect = [&](const ADDRINT b, const ADDRINT e) noexcept {
                if (e <= b) {
                    return;
                }
                if (ranges != nullptr) {
                    if (count > 0 && b < prevStart) {
                        alreadySorted = false;
                    }
                    prevStart       = b;
                    ranges[count++] = detail::AddrRange{ b, e };
                } else {
                    if (b < minBase) {
                        minBase = b;
                    }
                    if (e > maxEnd) {
                        maxEnd = e;
                    }
                }
            };

            #if VECTOR_LOOKUP
                for (const ActiveBufferEntry& entry : bufs) {
                    ADDRINT b, e;
                    RangeToStartEnd(entry.range, b, e);
                    collect(b, e);
                }
            #else
                for (const auto& kv : bufs) {
                    collect(kv.second->initial(), kv.second->final());
                }
            #endif

            if (ranges != nullptr) {
                detail::PackRangesIntoSlots(ranges, count, alreadySorted, next);
            } else if (minBase < maxEnd) {
                next.slots[0] = MakeTargetSlot(minBase, maxEnd);
            }
        #else
            BufferInterface* const b = mainThread.m_activeBuffer;
            if (b != nullptr) {
                const ADDRINT start = b->initial();
                const ADDRINT end   = b->final();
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

        static constexpr size_t   kFastReadSlots          = TARGET_RANGE_SLOTS;
        //static constexpr uint64_t kPreciseRefillWatermark = 64; //in compiling-option.h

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

        alignas(64) inline HotSlot g_hot[kFastReadSlots]; // 2 x 24 B = 48 B (1 cache line)
        inline SlotMeta            g_meta[kFastReadSlots];
        inline size_t              g_nextVictim       = 0;
        inline uint32_t            g_armedApproxCount = 0;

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
                slot.budget -= hit * AccessSize;
                anyHit |= hit;
            }

            const ADDRINT inTarget =
                (TargetInstrumentation::IsInTargetRange(ea IF_COMMA_CAUTIOUS_RANGE_CHECK(AccessSize)) != 0);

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
            const bool     wasPrecise    = g_meta[idx].isPrecise;

            g_hot[idx].span       = 0;
            g_hot[idx].budget     = 0;
            g_meta[idx].buffer    = nullptr;
            g_meta[idx].isPrecise = false;
            if (!wasPrecise) {
                --g_armedApproxCount;
            }

            if (consumedBytes > 0) {
                AccessHandler::CommitFastReadSkip(buf, consumedBytes, consumedBytes >> shift);
            }
        }

        inline void SyncAndDisarmBuffer(const BufferInterface* const target) {
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == target) {
                    SyncAndDisarmSlot(i);
                }
            }
        }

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

        inline void SyncAndDisarmApprox() {
            if (g_armedApproxCount == 0) {
                return;
            }
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer != nullptr && !g_meta[i].isPrecise) {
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
            if (!isPrecise && dataSizeShift > 3) {
                return; // Keep <8>/<16>/<32>/<64> safe from elements wider than 8 bytes
            }

            //constexpr uint64_t kMaxArmBytes = 1ULL << 30; //in compiling-options.h
            const uint64_t maxElems         = kMaxArmBytes >> dataSizeShift;
            const uint64_t clampedElems     = (elementsAvailable > maxElems) ? maxElems : elementsAvailable;
            const uint64_t budgetBytes      = clampedElems << dataSizeShift;

            size_t idx = kFastReadSlots;
            for (size_t i = 0; i < kFastReadSlots; ++i) {
                if (g_meta[i].buffer == buf) { idx = i; break; }
            }
            if (idx != kFastReadSlots && isPrecise &&
                g_hot[idx].base == base && g_hot[idx].span == span &&
                g_hot[idx].budget >= kPreciseRefillWatermark) {
                return; // Already armed with plenty of budget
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
            if (!isPrecise) {
                ++g_armedApproxCount;
            }
        }

    } // namespace FastReadSkip
#endif

#endif /*TARGET_INSTRUMENTATION_H*/