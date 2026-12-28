#include "pintool-control.h"
#include <iostream>

namespace PintoolControl {
    GeneralBufferTable g_generalBuffers;
    ThreadControl g_mainThreadControl(-1);

    #if PIN_LOCKED 
        ThreadControlMap threadControlMap;  
        static PIN_LOCK tcMap_lock;
    #endif

    #if ENABLE_FAST_READ_SKIP
        inline void ReArmActiveBuffers(const ThreadControl& mainThread) {
            const bool injEnabled = mainThread.isThreadInjectionEnabled();
            #if MULTIPLE_ACTIVE_BUFFERS
                size_t armed = 0;
                #if VECTOR_LOOKUP
                    for (const ActiveBufferEntry& entry : mainThread.m_activeBuffers) {
                        entry.buffer->TryArmFastReadSkip(injEnabled);
                        if (++armed >= FastReadSkip::kFastReadSlots) break;
                    }
                #else
                    for (const auto& [addr, buf] : mainThread.m_activeBuffers) {
                        buf->TryArmFastReadSkip(injEnabled);
                        if (++armed >= FastReadSkip::kFastReadSlots) break;
                    }
                #endif
            #else
                if (mainThread.m_activeBuffer != nullptr) {
                    mainThread.m_activeBuffer->TryArmFastReadSkip(injEnabled);
                }
            #endif
        }
    #endif


    VOID enable_global_injection(IF_PIN_LOCKED(const THREADID threadId)) {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId))); 
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif
        tdata.m_injectionEnabled = true;
    }

    VOID disable_global_injection(IF_PIN_LOCKED(const THREADID threadId)) {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif
        tdata.m_injectionEnabled = false;
    }

#if !PIN_LOCKED
        ADDRINT PIN_FAST_ANALYSIS_CALL StartLevelFastIf() {
            const int64_t cur = PintoolControl::g_mainThreadControl.m_level;
            #if ENABLE_FAST_READ_SKIP
                const ADDRINT needSync = static_cast<ADDRINT>((cur == 0) & (FastReadSkip::HasAnyArmedSpan() != 0));
                PintoolControl::g_mainThreadControl.m_level = cur + (needSync ^ 1);
                return needSync;
            #else
                PintoolControl::g_mainThreadControl.m_level = cur + 1;
                return 0;
            #endif
        }

        VOID PIN_FAST_ANALYSIS_CALL StartLevelFastThen() {
            #if ENABLE_FAST_READ_SKIP
                FastReadSkip::SyncAndDisarmAll();
            #endif
            PintoolControl::g_mainThreadControl.m_level++;
        }

        ADDRINT PIN_FAST_ANALYSIS_CALL EndLevelFastIf() {
            const int64_t cur = PintoolControl::g_mainThreadControl.m_level;
            #if ENABLE_FAST_READ_SKIP
                const ADDRINT needSync = static_cast<ADDRINT>((cur == 1) & (FastReadSkip::HasAnyArmedSpan() != 0));
                PintoolControl::g_mainThreadControl.m_level = cur - (needSync ^ 1);
                return needSync;
            #else
                PintoolControl::g_mainThreadControl.m_level = cur - 1;
                return 0;
            #endif
        }

        VOID PIN_FAST_ANALYSIS_CALL EndLevelFastThen() {
            #if ENABLE_FAST_READ_SKIP
                FastReadSkip::SyncAndDisarmAll();
            #endif
            PintoolControl::g_mainThreadControl.m_level--;
        }
    #endif

    VOID start_level(IF_PIN_LOCKED_COMMA(const THREADID threadId) const int64_t level) {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif

        tdata.m_level++;

        const bool trackOverall = !TargetInstrumentation::g_disableOverallMemCount;
        if (trackOverall) {
            g_layerTrie.FlushOverall(g_accessCounter);
        }
        #if BUFFERS_LAYERED_COUNTER
            const bool trackTarget = !TargetInstrumentation::g_disableTargetMemCount;
            if (trackTarget) {
                g_layerTrie.FlushBuffers(g_buffersAccessCounter);
            }
            if (trackOverall || trackTarget) {
                g_layerTrie.StartLevel(level);
            }
        #else
            if (trackOverall) {
                g_layerTrie.StartLevel(level);
            }
        #endif
    }

    VOID end_level(IF_PIN_LOCKED(const THREADID threadId)) {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif

        tdata.m_level--;

        const bool trackOverall = !TargetInstrumentation::g_disableOverallMemCount;
        if (trackOverall) {
            g_layerTrie.FlushOverall(g_accessCounter);
        }
        #if BUFFERS_LAYERED_COUNTER
            const bool trackTarget = !TargetInstrumentation::g_disableTargetMemCount;
            if (trackTarget) {
                g_layerTrie.FlushBuffers(g_buffersAccessCounter);
            }
            if (trackOverall || trackTarget) {
                g_layerTrie.EndLevel();
            }
        #else
            if (trackOverall) {
                g_layerTrie.EndLevel();
            }
        #endif
    }

    VOID next_period(const bool isLinearIncrement, const int64_t orNewSetValue) {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

        if (isLinearIncrement) {
            ++g_currentPeriod;
        } else {
            if (g_currentPeriod != orNewSetValue) {
                g_currentPeriod = orNewSetValue;
            } else {
                return;
            }            
        }

        ThreadControl& tdata = PintoolControl::g_mainThreadControl;

        #if MULTIPLE_ACTIVE_BUFFERS
            #if VECTOR_LOOKUP
                for (const auto& activeBuffer : tdata.m_activeBuffers) {
                    activeBuffer.buffer->NextPeriod(g_currentPeriod);
                }
            #else
                for (const auto& [_, activeBuffer] : tdata.m_activeBuffers) {
                    activeBuffer->NextPeriod(g_currentPeriod);
                }
            #endif
        #else
            if (tdata.m_activeBuffer != nullptr) {
                tdata.m_activeBuffer->NextPeriod(g_currentPeriod);
            }
        #endif

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
    }

    /* ===================================================================== */
    /* add_approx / remove_approx                                            */
    /* ===================================================================== */

    #if MULTIPLE_ACTIVE_BUFFERS
        #if VECTOR_LOOKUP
            struct ActiveInsertPos {};

            static inline BufferInterface* FindOverlappingActive(
                const ThreadControl& tc,
                const ADDRINT start,
                const ADDRINT end,
                ActiveInsertPos& /*hint*/)
            {
                const EntryRange range(start, end);
                for (const ActiveBufferEntry& entry : tc.m_activeBuffers) {
                    if (entry.range.Overlaps(range)) {
                        return entry.buffer;
                    }
                }
                return nullptr;
            }

            static inline void InsertActive(
                ThreadControl& tc,
                const ADDRINT start,
                const ADDRINT end,
                BufferInterface* const buf,
                const ActiveInsertPos& /*hint*/)
            {
                tc.m_activeBuffers.push_back({EntryRange(start, end), buf});
            }

            static inline bool RetireAndEraseActive(
                ThreadControl& tc,
                const ADDRINT start,
                const ADDRINT end,
                const bool giveAwayRecords,
                const bool conditionalErase,
                bool& wasRemoved,
                size_t& removedIdx,
                size_t& preRemoveSize)
            {
                const EntryRange range(start, end);
                auto& bufs     = tc.m_activeBuffers;
                const size_t n = bufs.size();
                for (size_t i = 0; i < n; ++i) {
                    if (bufs[i].range.IsEqual(range)) {
                        BufferInterface* const buf = bufs[i].buffer;
                        #if ENABLE_FAST_READ_SKIP
                            FastReadSkip::SyncAndDisarmBuffer(buf);
                        #endif
                        const bool retired = buf->RetireBuffer(giveAwayRecords);
                        if (!conditionalErase || retired) {
                            preRemoveSize = n;
                            removedIdx    = i;
                            bufs[i]       = bufs[n - 1];
                            bufs.pop_back();
                            wasRemoved    = true;
                        }
                        return true;
                    }
                }
                return false;
            }
        #else
            using ActiveInsertPos = ActiveBuffers::const_iterator;

            static inline BufferInterface* FindOverlappingActive(
                const ThreadControl& tc,
                const ADDRINT start,
                const ADDRINT end,
                ActiveInsertPos& hint)
            {
                const HalfOpenRange range(start, end);
                hint = tc.m_activeBuffers.lower_bound(range);
                if (hint != tc.m_activeBuffers.cend() && !tc.m_activeBuffers.key_comp()(range, hint->first)) {
                    return hint->second;
                }
                return nullptr;
            }

            static inline void InsertActive(
                ThreadControl& tc,
                const ADDRINT start,
                const ADDRINT end,
                BufferInterface* const buf,
                const ActiveInsertPos& hint)
            {
                tc.m_activeBuffers.insert(hint, {HalfOpenRange(start, end), buf});
            }

            static inline bool RetireAndEraseActive(
                ThreadControl& tc,
                const ADDRINT start,
                const ADDRINT end,
                const bool giveAwayRecords,
                const bool conditionalErase,
                bool& wasRemoved)
            {
                const HalfOpenRange range(start, end);
                const ActiveBuffers::const_iterator it = tc.m_activeBuffers.find(range);
                if (it != tc.m_activeBuffers.cend() && it->first.IsEqual(range)) {
                    #if ENABLE_FAST_READ_SKIP
                        FastReadSkip::SyncAndDisarmBuffer(it->second);
                    #endif
                    const bool retired = it->second->RetireBuffer(giveAwayRecords);
                    if (!conditionalErase || retired) {
                        tc.m_activeBuffers.erase(it);
                        wasRemoved = true;
                    }
                    return true;
                }
                return false;
            }
        #endif
    #else
        struct ActiveInsertPos {};

        static inline BufferInterface* FindOverlappingActive(
            const ThreadControl& tc,
            const ADDRINT /*start*/,
            const ADDRINT /*end*/,
            ActiveInsertPos& /*hint*/)
        {
            return tc.m_activeBuffer;
        }

        static inline void InsertActive(
            ThreadControl& tc,
            const ADDRINT /*start*/,
            const ADDRINT /*end*/,
            BufferInterface* const buf,
            const ActiveInsertPos& /*hint*/)
        {
            tc.m_activeBuffer = buf;
        }

        static inline bool RetireAndEraseActive(
            ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end,
            const bool giveAwayRecords,
            const bool conditionalErase,
            bool& wasRemoved)
        {
            const HalfOpenRange range(start, end);
            if (tc.m_activeBuffer != nullptr && tc.m_activeBuffer->IsEqual(range)) {
                #if ENABLE_FAST_READ_SKIP
                    FastReadSkip::SyncAndDisarmBuffer(tc.m_activeBuffer);
                #endif
                const bool retired = tc.m_activeBuffer->RetireBuffer(giveAwayRecords);
                if (!conditionalErase || retired) {
                    tc.m_activeBuffer = nullptr;
                    wasRemoved = true;
                }
                return true;
            }
            return false;
        }
    #endif

    VOID add_approx(
        IF_PIN_LOCKED_COMMA(const THREADID threadId)
        const ADDRINT start_address,
        const ADDRINT end_address,
        const int64_t bufferId,
        const int64_t configurationId,
        const size_t dataSizeInBytes,
        const bool isPrecise)
    {
        ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
        bool boundsChanged        = false;
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
            size_t prevActiveCount = 0;
        #endif

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

        ActiveInsertPos mainHint;
        BufferInterface* approxBuffer = FindOverlappingActive(mainThread, start_address, end_address, mainHint);

        if (approxBuffer == nullptr) {
            const GeneralBufferKey generalBufferKey{start_address, end_address, bufferId, configurationId, dataSizeInBytes, isPrecise};
            approxBuffer = PintoolControl::g_generalBuffers.Find(generalBufferKey);

            if (approxBuffer != nullptr) {
                approxBuffer->ReactivateBuffer(g_currentPeriod);
            } else {
                const InjectorConfigurationMap::const_iterator bcIt = g_injectorConfigurations.find(configurationId);

                if (bcIt == g_injectorConfigurations.cend()) {
                    std::cerr << "ApproxSS Error: Configuration " << configurationId << " not found." << std::endl;
                    PIN_ExitProcess(EXIT_FAILURE);
                }

                if (isPrecise) {
                    approxBuffer = new PreciseBuffer(start_address, end_address, bufferId, g_currentPeriod, dataSizeInBytes, *bcIt->second);
                } else {
                    approxBuffer = new ChosenTermApproximateBuffer(start_address, end_address, bufferId, g_currentPeriod, dataSizeInBytes, *bcIt->second);
                }

                PintoolControl::g_generalBuffers.Insert(generalBufferKey, std::unique_ptr<BufferInterface>(approxBuffer));
            }

            #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                prevActiveCount = mainThread.m_activeBuffers.size();
            #endif
            InsertActive(mainThread, start_address, end_address, approxBuffer, mainHint);
            boundsChanged = true;
        }
        #if !PIN_LOCKED
            else {
                std::cout << "ApproxSS Warning: approximate buffer (id: " << bufferId << ") already active. Ignoring addition request." << std::endl;
            }
        #endif

        #if PIN_LOCKED
            {
                ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
                ActiveInsertPos localHint;

                if (FindOverlappingActive(localThread, start_address, end_address, localHint) == nullptr) {
                    approxBuffer->ReactivateBuffer(g_currentPeriod);
                    InsertActive(localThread, start_address, end_address, approxBuffer, localHint);
                    boundsChanged = true;
                } else {
                    std::cout << "ApproxSS Warning: approximate buffer (id: " << bufferId << ") already active in thread " << threadId << ". Ignoring addition request." << std::endl;
                }
            }
        #endif

        if (boundsChanged) {
            #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP && !PIN_LOCKED
                if (__builtin_expect(prevActiveCount < TARGET_RANGE_SLOTS, 1)) {
                    TargetInstrumentation::AddTargetBoundSlot(prevActiveCount, approxBuffer->initial(), approxBuffer->final());
                } else {
                    TargetInstrumentation::UpdateTargetBounds(mainThread);
                }
            #else
                TargetInstrumentation::UpdateTargetBounds(mainThread);
            #endif
        }

        #if ENABLE_READ_THEN_STATS
            ++g_readStats.addApproxCalls;
            #if MULTIPLE_ACTIVE_BUFFERS
                const size_t activeBucket = ActiveBucket(PintoolControl::g_mainThreadControl.m_activeBuffers.size());
            #else
                const size_t activeBucket = ActiveBucket(1);
            #endif
            ++g_readStats.addByActive[activeBucket];
            #if MULTIPLE_ACTIVE_BUFFERS
                if (PintoolControl::g_mainThreadControl.m_activeBuffers.size() > g_readStats.maxActiveBuffers) {
                    g_readStats.maxActiveBuffers = PintoolControl::g_mainThreadControl.m_activeBuffers.size();
                }
            #else
                if (1 > g_readStats.maxActiveBuffers) {
                    g_readStats.maxActiveBuffers = 1;
                }
            #endif
        #endif

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)

        #if ENABLE_FAST_READ_SKIP
            if (boundsChanged) {
                if (isPrecise) {
                    const ADDRINT b = approxBuffer->initial();
                    const ADDRINT e = approxBuffer->final();
                    FastReadSkip::ArmSlot(approxBuffer, b, e - b, 1ULL << 30, 0, true);
                } else {
                    approxBuffer->TryArmFastReadSkip(mainThread.isThreadInjectionEnabled());
                }
            }
        #endif
    }

    VOID remove_approx(
        IF_PIN_LOCKED_COMMA(const THREADID threadId)
        const ADDRINT start_address,
        const ADDRINT end_address,
        const bool giveAwayRecords)
    {
        ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
        bool boundsChanged        = false;
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
            size_t removedIdx     = 0;
            size_t preRemoveSize  = 0;
        #endif

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

        #if PIN_LOCKED
            {
                ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
                #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                    size_t localIdx = 0, localPre = 0;
                    if (!RetireAndEraseActive(localThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/false, boundsChanged, localIdx, localPre)) {
                #else
                    if (!RetireAndEraseActive(localThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/false, boundsChanged)) {
                #endif
                    std::cout << "ApproxSS Warning: approximate buffer not found for removal in thread " << threadId << ". Ignoring request." << std::endl;
                }
            }
        #endif

        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
            const bool foundMain = RetireAndEraseActive(mainThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/true, boundsChanged, removedIdx, preRemoveSize);
        #else
            const bool foundMain = RetireAndEraseActive(mainThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/true, boundsChanged);
        #endif

        #if !PIN_LOCKED
            if (!foundMain) {
                std::cout << "ApproxSS Warning: approximate buffer [" << (size_t)start_address << "; " << (size_t)end_address << "] not found for removal. Ignoring request." << std::endl;
            }
        #else
            (void)foundMain;
        #endif

        if (boundsChanged) {
            #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP && !PIN_LOCKED
                if (__builtin_expect(preRemoveSize <= TARGET_RANGE_SLOTS, 1)) {
                    TargetInstrumentation::RemoveTargetBoundSlot(removedIdx, preRemoveSize);
                } else {
                    TargetInstrumentation::UpdateTargetBounds(mainThread);
                }
            #else
                TargetInstrumentation::UpdateTargetBounds(mainThread);
            #endif
        }

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)

        #if ENABLE_FAST_READ_SKIP
            #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP && !PIN_LOCKED
                if (__builtin_expect(preRemoveSize > FastReadSkip::kFastReadSlots, 0)) {
                    ReArmActiveBuffers(g_mainThreadControl);
                }
            #else
                ReArmActiveBuffers(g_mainThreadControl);
            #endif
        #endif
    }

}