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
        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif
        tdata.m_injectionEnabled = true;
    }

    VOID disable_global_injection(IF_PIN_LOCKED(const THREADID threadId)) {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmApprox();
        #endif

        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif
        tdata.m_injectionEnabled = false;
    }

    #if !PIN_LOCKED
        VOID PIN_FAST_ANALYSIS_CALL StartLevelFast() {
            ++PintoolControl::g_mainThreadControl.m_level;
        }

        #if ENABLE_FAST_READ_SKIP
            ADDRINT PIN_FAST_ANALYSIS_CALL EndLevelFastIf() {
                const int64_t cur = PintoolControl::g_mainThreadControl.m_level;
                const ADDRINT needSync = static_cast<ADDRINT>((cur == 1) & (FastReadSkip::g_armedApproxCount != 0));
                PintoolControl::g_mainThreadControl.m_level = cur - (needSync ^ 1);
                return needSync;
            }

            VOID PIN_FAST_ANALYSIS_CALL EndLevelFastThen() {
                FastReadSkip::SyncAndDisarmApprox();
                PintoolControl::g_mainThreadControl.m_level--;
            }
        #else
            VOID PIN_FAST_ANALYSIS_CALL EndLevelFast() {
                --PintoolControl::g_mainThreadControl.m_level;
            }
        #endif
    #endif

    VOID start_level(IF_PIN_LOCKED_COMMA(const THREADID threadId) const int64_t level) {
        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif

        #if ENABLE_FAST_READ_SKIP
            #if BUFFERS_LAYERED_COUNTER
                if (!TargetInstrumentation::g_disableTargetMemCount) {
                    FastReadSkip::SyncAndDisarmAll();
                } else
            #endif
            if (tdata.m_level == 0) {
                FastReadSkip::SyncAndDisarmApprox();
            }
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
        #if PIN_LOCKED
            ThreadControl& tdata = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            ThreadControl& tdata = PintoolControl::g_mainThreadControl;
        #endif

        #if ENABLE_FAST_READ_SKIP
            #if BUFFERS_LAYERED_COUNTER
                if (!TargetInstrumentation::g_disableTargetMemCount) {
                    FastReadSkip::SyncAndDisarmAll();
                } else
            #endif
            if (tdata.m_level == 1) {
                FastReadSkip::SyncAndDisarmApprox();
            }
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

        #if ENABLE_PASSIVE_INJECTION
            for (const PassiveBufferEntry& entry : tdata.m_passiveBuffers) {
                if (!entry.buffer->IsInActiveList()) {
                    entry.buffer->NextPeriod(g_currentPeriod);
                }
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

            static inline BufferInterface* RetireAndEraseActive(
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
                        return buf;
                    }
                }
                return nullptr;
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

            static inline BufferInterface* RetireAndEraseActive(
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
                    BufferInterface* const buf = it->second;
                    #if ENABLE_FAST_READ_SKIP
                        FastReadSkip::SyncAndDisarmBuffer(buf);
                    #endif
                    const bool retired = buf->RetireBuffer(giveAwayRecords);
                    if (!conditionalErase || retired) {
                        tc.m_activeBuffers.erase(it);
                        wasRemoved = true;
                    }
                    return buf;
                }
                return nullptr;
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

        static inline BufferInterface* RetireAndEraseActive(
            ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end,
            const bool giveAwayRecords,
            const bool conditionalErase,
            bool& wasRemoved)
        {
            const HalfOpenRange range(start, end);
            if (tc.m_activeBuffer != nullptr && tc.m_activeBuffer->IsEqual(range)) {
                BufferInterface* const buf = tc.m_activeBuffer;
                #if ENABLE_FAST_READ_SKIP
                    FastReadSkip::SyncAndDisarmBuffer(buf);
                #endif
                const bool retired = buf->RetireBuffer(giveAwayRecords);
                if (!conditionalErase || retired) {
                    tc.m_activeBuffer = nullptr;
                    wasRemoved = true;
                }
                return buf;
            }
            return nullptr;
        }
    #endif

    #if ENABLE_PASSIVE_INJECTION
        static inline BufferInterface* FindOverlappingPassive(
            const ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end)
        {
            const EntryRange range(start, end);
            for (const PassiveBufferEntry& entry : tc.m_passiveBuffers) {
                if (entry.range.Overlaps(range)) {
                    return entry.buffer;
                }
            }
            return nullptr;
        }

        static inline void InsertPassive(
            ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end,
            BufferInterface* const buf)
        {
            tc.m_passiveBuffers.push_back({EntryRange(start, end), buf});
        }

        static inline BufferInterface* FindPassiveExact(
            const ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end)
        {
            const EntryRange range(start, end);
            for (const PassiveBufferEntry& entry : tc.m_passiveBuffers) {
                if (entry.range.IsEqual(range)) {
                    return entry.buffer;
                }
            }
            return nullptr;
        }

        static inline BufferInterface* ErasePassiveExact(
            ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end)
        {
            const EntryRange range(start, end);
            auto& bufs     = tc.m_passiveBuffers;
            const size_t n = bufs.size();
            for (size_t i = 0; i < n; ++i) {
                if (bufs[i].range.IsEqual(range)) {
                    BufferInterface* const buf = bufs[i].buffer;
                    bufs[i] = bufs[n - 1];
                    bufs.pop_back();
                    return buf;
                }
            }
            return nullptr;
        }

        static inline BufferInterface* FindActiveExact(
            const ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end)
        {
        #if MULTIPLE_ACTIVE_BUFFERS
            #if VECTOR_LOOKUP
                const EntryRange range(start, end);
                for (const ActiveBufferEntry& entry : tc.m_activeBuffers) {
                    if (entry.range.IsEqual(range)) {
                        return entry.buffer;
                    }
                }
                return nullptr;
            #else
                const HalfOpenRange range(start, end);
                const ActiveBuffers::const_iterator it = tc.m_activeBuffers.find(range);
                if (it != tc.m_activeBuffers.cend() && it->first.IsEqual(range)) {
                    return it->second;
                }
                return nullptr;
            #endif
        #else
            const HalfOpenRange range(start, end);
            if (tc.m_activeBuffer != nullptr && tc.m_activeBuffer->IsEqual(range)) {
                return tc.m_activeBuffer;
            }
            return nullptr;
        #endif
        }

        static inline BufferInterface* DetachActiveExact(
            ThreadControl& tc,
            const ADDRINT start,
            const ADDRINT end,
            bool& boundsChanged
            #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                , size_t& removedIdx
                , size_t& preRemoveSize
            #endif
        )
        {
        #if MULTIPLE_ACTIVE_BUFFERS
            #if VECTOR_LOOKUP
                const EntryRange range(start, end);
                auto& bufs     = tc.m_activeBuffers;
                const size_t n = bufs.size();
                for (size_t i = 0; i < n; ++i) {
                    if (bufs[i].range.IsEqual(range)) {
                        BufferInterface* const buf = bufs[i].buffer;
                        removedIdx    = i;
                        preRemoveSize = n;
                        bufs[i]       = bufs[n - 1];
                        bufs.pop_back();
                        boundsChanged = true;
                        return buf;
                    }
                }
                return nullptr;
            #else
                const HalfOpenRange range(start, end);
                const ActiveBuffers::const_iterator it = tc.m_activeBuffers.find(range);
                if (it != tc.m_activeBuffers.cend() && it->first.IsEqual(range)) {
                    BufferInterface* const buf = it->second;
                    tc.m_activeBuffers.erase(it);
                    boundsChanged = true;
                    return buf;
                }
                return nullptr;
            #endif
        #else
            const HalfOpenRange range(start, end);
            if (tc.m_activeBuffer != nullptr && tc.m_activeBuffer->IsEqual(range)) {
                BufferInterface* const buf = tc.m_activeBuffer;
                tc.m_activeBuffer = nullptr;
                boundsChanged     = true;
                return buf;
            }
            return nullptr;
        #endif
        }
    #endif

    VOID add_approx(
        IF_PIN_LOCKED_COMMA(const THREADID threadId)
        const ADDRINT start_address,
        const ADDRINT end_address,
        const int64_t bufferId,
        const int64_t configurationId,
        const size_t dataSizeInBytes,
        const BufferMode bufferMode)
    {
        const bool isPrecise   = IsPreciseMode(bufferMode);
        const bool wantActive  = IsActiveMode(bufferMode);
    #if ENABLE_PASSIVE_INJECTION
        const bool wantPassive = IsPassiveMode(bufferMode);
    #else
        constexpr bool wantPassive = false;
        if (__builtin_expect(IsPassiveMode(bufferMode), 0)) {
            static bool s_warnedAddApproxPassive{false};
            WarnPassiveDisabledOnce(s_warnedAddApproxPassive,
                "add_approx received a passive buffer mode while with ENABLE_PASSIVE_INJECTION off");
        }
    #endif

        if (__builtin_expect(!wantActive && !wantPassive, 0)) {
            return;
        }

        ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
        bool boundsChanged        = false;
    #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
        size_t prevActiveCount = 0;
    #endif

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

        ActiveInsertPos mainHint;
        BufferInterface* approxBuffer = nullptr;
        bool alreadyExists            = false;

        if (__builtin_expect(wantActive, 1)) {
            approxBuffer = FindOverlappingActive(mainThread, start_address, end_address, mainHint);
            if (__builtin_expect(approxBuffer != nullptr, 0)) {
                alreadyExists = true;
                std::cout << "ApproxSS Warning: approximate buffer (id: " << bufferId
                        << ") already active. Use promote_approx to change mode." << std::endl;
            }
        }

    #if ENABLE_PASSIVE_INJECTION
        if (__builtin_expect(!alreadyExists && wantPassive, 0)) {
            if (FindOverlappingPassive(mainThread, start_address, end_address) != nullptr) {
                alreadyExists = true;
                std::cout << "ApproxSS Warning: approximate buffer (id: " << bufferId
                        << ") already passive. Use promote_approx to change mode." << std::endl;
            }
        }
    #endif

        if (__builtin_expect(!alreadyExists, 1)) {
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

                const auto& injCfg = *bcIt->second;

                if (isPrecise || injCfg.GetBufferMode() == BufferMode::Precise) {
                    approxBuffer = new PreciseBuffer(start_address, end_address, bufferId, g_currentPeriod, dataSizeInBytes, injCfg);
                } else {
                    approxBuffer = new ChosenTermApproximateBuffer(start_address, end_address, bufferId, g_currentPeriod, dataSizeInBytes, injCfg);
                }

                PintoolControl::g_generalBuffers.Insert(generalBufferKey, std::unique_ptr<BufferInterface>(approxBuffer));
            }

            if (__builtin_expect(wantActive, 1)) {
    #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                prevActiveCount = mainThread.m_activeBuffers.size();
    #endif
                InsertActive(mainThread, start_address, end_address, approxBuffer, mainHint);
    #if ENABLE_PASSIVE_INJECTION
                approxBuffer->AddLiveFlags(BufferLiveFlags::Active);
    #endif
                boundsChanged = true;
            }

    #if ENABLE_PASSIVE_INJECTION
            if (__builtin_expect(wantPassive, 0)) {
                InsertPassive(mainThread, start_address, end_address, approxBuffer);
                approxBuffer->AddLiveFlags(BufferLiveFlags::Passive);
            }
    #endif
        }

    #if PIN_LOCKED
        if (wantActive && approxBuffer != nullptr) {
            ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
            ActiveInsertPos localHint;

            if (FindOverlappingActive(localThread, start_address, end_address, localHint) == nullptr) {
                approxBuffer->ReactivateBuffer(g_currentPeriod);
                InsertActive(localThread, start_address, end_address, approxBuffer, localHint);
                boundsChanged = true;
            } else {
                std::cout << "ApproxSS Warning: approximate buffer (id: " << bufferId
                        << ") already active in thread " << threadId << ". Ignoring addition request." << std::endl;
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
        if (boundsChanged) {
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
        }
    #endif

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)

    #if ENABLE_FAST_READ_SKIP
        if (boundsChanged) {
            approxBuffer->TryArmFastReadSkip(mainThread.isThreadInjectionEnabled());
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
        size_t removedIdx    = 0;
        size_t preRemoveSize = 0;
    #endif

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

    #if PIN_LOCKED
        {
            ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
            bool localBoundsChanged    = false;
            #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                size_t localIdx = 0, localPre = 0;
                if (RetireAndEraseActive(localThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/false, localBoundsChanged, localIdx, localPre) == nullptr) {
            #else
                if (RetireAndEraseActive(localThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/false, localBoundsChanged) == nullptr) {
            #endif
                std::cout << "ApproxSS Warning: approximate buffer not found for removal in thread " << threadId << ". Ignoring request." << std::endl;
            }
        }
    #endif

    #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
        BufferInterface* const mainBuf = RetireAndEraseActive(mainThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/true, boundsChanged, removedIdx, preRemoveSize);
    #else
        BufferInterface* const mainBuf = RetireAndEraseActive(mainThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/true, boundsChanged);
    #endif

        bool foundPassive = false;
    #if ENABLE_PASSIVE_INJECTION
        if (mainBuf != nullptr) {
            // Only clear Active / drop passive partner once mainThread actually retired & erased the buffer
            if (boundsChanged) {
                mainBuf->ClearLiveFlags(BufferLiveFlags::Active);
                if (__builtin_expect(mainBuf->IsInPassiveList(), 0)) {
                    BufferInterface* const passiveBuf = ErasePassiveExact(mainThread, start_address, end_address);
                    if (passiveBuf != nullptr) {
                        foundPassive = true;
                        passiveBuf->ClearLiveFlags(BufferLiveFlags::Passive);
                    }
                }
            }
        } else {
            // Not in m_activeBuffers: check passive-only list
            BufferInterface* const passiveBuf = ErasePassiveExact(mainThread, start_address, end_address);
            if (passiveBuf != nullptr) {
                foundPassive = true;
                passiveBuf->ClearLiveFlags(BufferLiveFlags::Passive);
                passiveBuf->RetireBuffer(giveAwayRecords);
            }
        }
    #endif

    #if !PIN_LOCKED
        if (mainBuf == nullptr && !foundPassive) {
            std::cout << "ApproxSS Warning: approximate buffer [" << (size_t)start_address
                    << "; " << (size_t)end_address << "] not found for removal. Ignoring request." << std::endl;
        }
    #else
        (void)foundPassive;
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
        if (boundsChanged) {
    #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP && !PIN_LOCKED
            if (__builtin_expect(preRemoveSize > FastReadSkip::kFastReadSlots, 0)) {
                ReArmActiveBuffers(g_mainThreadControl);
            }
    #else
            ReArmActiveBuffers(g_mainThreadControl);
    #endif
        }
    #endif
    }

    #if ENABLE_PASSIVE_INJECTION
        VOID mark_time(
            IF_PIN_LOCKED_COMMA(const THREADID threadId)
            const uint64_t elapsedTime,
            const bool isPreciseTime)
        {
            if (elapsedTime == 0) {
                return;
            }

            IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

            ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
            const ThreadControl& interestControl =
            #if PIN_LOCKED
                *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
            #else
                mainThread;
            #endif

            const bool isThreadInj = interestControl.isThreadInjectionEnabled();
            const bool mayInject   = !isPreciseTime && isThreadInj;

            /*std::cout << "mark_time: " << elapsedTime << " elapsedTime" << ","
            << " isPreciseTime: " << elapsedTime << ","
            << " isThreadInj: " << isThreadInj << ","
            << " mayInject: " << mayInject <<
            " for  " << mainThread.m_passiveBuffers.size() << " buffers" << std::endl;*/

            for (const PassiveBufferEntry& entry : mainThread.m_passiveBuffers) {
                BufferInterface* const buf = entry.buffer;
                #if ENABLE_FAST_READ_SKIP
                    if (mayInject && FastReadSkip::g_armedApproxCount != 0) {
                        FastReadSkip::SyncAndDisarmBuffer(buf);
                    }
                #endif
                buf->ApplyPassiveTime(elapsedTime, isPreciseTime, isThreadInj);
            }

            IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
        }

        VOID promote_approx(
            IF_PIN_LOCKED_COMMA(const THREADID threadId)
            const ADDRINT start_address,
            const ADDRINT end_address,
            const BufferMode targetMode)
        {
            if (targetMode != BufferMode::Active && targetMode != BufferMode::ActiveAndPassive) {
                std::cout << "ApproxSS Warning: promote_approx expects Active or ActiveAndPassive targetMode." << std::endl;
                return;
            }

            ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
            bool boundsChanged        = false;
            BufferInterface* buf      = nullptr;
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
            size_t prevActiveCount = 0;
        #endif

            IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

            const bool wantPassive = (targetMode == BufferMode::ActiveAndPassive);

            // Case 1: Passive -> Active or ActiveAndPassive
            buf = FindPassiveExact(mainThread, start_address, end_address);
            if (buf != nullptr) {
                if (!buf->IsInActiveList()) {
                    ActiveInsertPos mainHint;
                    if (FindOverlappingActive(mainThread, start_address, end_address, mainHint) != nullptr) {
                        std::cout << "ApproxSS Warning: promote_approx overlaps an already-active buffer. Ignoring." << std::endl;
                        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                        return;
                    }
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                    prevActiveCount = mainThread.m_activeBuffers.size();
        #endif
                    InsertActive(mainThread, start_address, end_address, buf, mainHint);
                    buf->AddLiveFlags(BufferLiveFlags::Active);
                    boundsChanged = true;
                }

                if (!wantPassive) {
                    ErasePassiveExact(mainThread, start_address, end_address);
                    buf->ClearLiveFlags(BufferLiveFlags::Passive);
                }
            } else if (wantPassive) {
                // Case 2: Active -> ActiveAndPassive
                buf = FindActiveExact(mainThread, start_address, end_address);
                if (buf == nullptr) {
                    std::cout << "ApproxSS Warning: promote_approx buffer [" << (size_t)start_address
                            << "; " << (size_t)end_address << "] not found." << std::endl;
                    IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                    return;
                }
                if (buf->IsPrecise()) {
                    std::cout << "ApproxSS Warning: cannot promote Precise buffer to ActiveAndPassive." << std::endl;
                    IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                    return;
                }
                if (!buf->IsInPassiveList()) {
                    InsertPassive(mainThread, start_address, end_address, buf);
                    buf->AddLiveFlags(BufferLiveFlags::Passive);
                }
            } else {
                std::cout << "ApproxSS Warning: promote_approx buffer [" << (size_t)start_address
                        << "; " << (size_t)end_address << "] not found in passive list." << std::endl;
                IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                return;
            }

        #if PIN_LOCKED
            if (boundsChanged && buf != nullptr) {
                ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
                ActiveInsertPos localHint;
                if (FindOverlappingActive(localThread, start_address, end_address, localHint) == nullptr) {
                    buf->ReactivateBuffer(g_currentPeriod);
                    InsertActive(localThread, start_address, end_address, buf, localHint);
                }
            }
        #endif

            if (boundsChanged) {
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP && !PIN_LOCKED
                if (__builtin_expect(prevActiveCount < TARGET_RANGE_SLOTS, 1)) {
                    TargetInstrumentation::AddTargetBoundSlot(prevActiveCount, buf->initial(), buf->final());
                } else {
                    TargetInstrumentation::UpdateTargetBounds(mainThread);
                }
        #else
                TargetInstrumentation::UpdateTargetBounds(mainThread);
        #endif
            }

            IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)

        #if ENABLE_FAST_READ_SKIP
            if (boundsChanged) {
                buf->TryArmFastReadSkip(mainThread.isThreadInjectionEnabled());
            }
        #endif
        }

        VOID demote_approx(
            IF_PIN_LOCKED_COMMA(const THREADID threadId)
            const ADDRINT start_address,
            const ADDRINT end_address,
            const BufferMode targetMode)
        {
            if (targetMode != BufferMode::Passive && targetMode != BufferMode::Active) {
                std::cout << "ApproxSS Warning: demote_approx expects Passive or Active targetMode." << std::endl;
                return;
            }

            ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
            bool boundsChanged        = false;
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
            size_t removedIdx    = 0;
            size_t preRemoveSize = 0;
        #endif

            IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

            if (targetMode == BufferMode::Active) {
                // ActiveAndPassive -> Active: simply drop from passive list
                BufferInterface* const buf = ErasePassiveExact(mainThread, start_address, end_address);
                if (buf == nullptr || !buf->IsInActiveList()) {
                    std::cout << "ApproxSS Warning: demote_approx to Active requires an ActiveAndPassive buffer." << std::endl;
                    if (buf != nullptr) {
                        InsertPassive(mainThread, start_address, end_address, buf);
                    }
                } else {
                    buf->ClearLiveFlags(BufferLiveFlags::Passive);
                }
                IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                return;
            }

            // targetMode == BufferMode::Passive: Active or ActiveAndPassive -> Passive
            BufferInterface* const checkBuf = FindActiveExact(mainThread, start_address, end_address);
            if (checkBuf == nullptr) {
                std::cout << "ApproxSS Warning: demote_approx buffer [" << (size_t)start_address
                        << "; " << (size_t)end_address << "] not found in active list." << std::endl;
                IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                return;
            }
            if (checkBuf->IsPrecise()) {
                std::cout << "ApproxSS Warning: cannot demote Precise buffer to Passive." << std::endl;
                IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
                return;
            }

        #if ENABLE_FAST_READ_SKIP
            if (FastReadSkip::g_armedApproxCount != 0) {
                FastReadSkip::SyncAndDisarmBuffer(checkBuf);
            }
        #endif

            // Commit pending permanent writes & restore temporary read/LSB-drop backups before leaving active mode
            checkBuf->FlushActiveErrorsToMemory();

        #if PIN_LOCKED
            {
                ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
                bool localChanged = false;
                #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
                    size_t localIdx = 0, localPre = 0;
                    BufferInterface* const localBuf = DetachActiveExact(localThread, start_address, end_address, localChanged, localIdx, localPre);
                #else
                    BufferInterface* const localBuf = DetachActiveExact(localThread, start_address, end_address, localChanged);
                #endif
                if (localBuf != nullptr) {
                    localBuf->RetireBuffer(/*giveAwayRecords=*/true); // balances localThread's ReactivateBuffer
                }
            }
        #endif

        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP
            BufferInterface* const buf = DetachActiveExact(mainThread, start_address, end_address, boundsChanged, removedIdx, preRemoveSize);
        #else
            BufferInterface* const buf = DetachActiveExact(mainThread, start_address, end_address, boundsChanged);
        #endif

            if (buf != nullptr) {
                buf->ClearLiveFlags(BufferLiveFlags::Active);
                if (!buf->IsInPassiveList()) {
                    InsertPassive(mainThread, start_address, end_address, buf);
                    buf->AddLiveFlags(BufferLiveFlags::Passive);
                }
            }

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
            if (boundsChanged) {
        #if MULTIPLE_ACTIVE_BUFFERS && VECTOR_LOOKUP && !PIN_LOCKED
                if (__builtin_expect(preRemoveSize > FastReadSkip::kFastReadSlots, 0)) {
                    ReArmActiveBuffers(g_mainThreadControl);
                }
        #else
                ReArmActiveBuffers(g_mainThreadControl);
        #endif
            }
        #endif
        }
    #else
        VOID mark_time_disabled() {
            static bool s_warned{false};
            WarnPassiveDisabledOnce(s_warned, "mark_time was called");
        }

        VOID promote_approx_disabled() {
            static bool s_warned{false};
            WarnPassiveDisabledOnce(s_warned, "promote_approx was called");
        }

        VOID demote_approx_disabled() {
            static bool s_warned{false};
            WarnPassiveDisabledOnce(s_warned, "demote_approx was called");
        }
    #endif

}