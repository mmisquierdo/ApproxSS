#include "pintool-control.h"
#include <iostream>

namespace PintoolControl {
    GeneralBufferTable g_generalBuffers;
    ThreadControl g_mainThreadControl(-1);

    #if PIN_LOCKED 
        ThreadControlMap threadControlMap;  
        static PIN_LOCK tcMap_lock;
    #endif

    TargetBounds g_targetBounds;

    #if MULTIPLE_ACTIVE_BUFFERS
        #if VECTOR_LOOKUP
            VOID SyncBounds() {
                ADDRINT minAddress;
                ADDRINT maxAddress;

                #if MULTIPLE_ACTIVE_BUFFERS
                    const ActiveBuffers& buffers = g_mainThreadControl.m_activeBuffers;
                    if (buffers.empty()) {
                        #if !CAUTIOUS_RANGE_CHECK
                            g_targetBounds.span = 0; // (ea - g_minimum_address) < 0 is always false for unsigned ADDRINT
                        #else
                            g_targetBounds.minimum_address = UINTPTR_MAX;
                            g_targetBounds.maximum_address = 0;
                        #endif
                        return;
                    }

                    minAddress = buffers[0].range.Start();
                    maxAddress = buffers[0].range.End();

                    for (size_t i = 1; i < buffers.size(); ++i) {
                        const EntryRange& r = buffers[i].range;
                        if (r.Start() < minAddress) minAddress = r.Start();
                        if (r.End() > maxAddress)   maxAddress = r.End();
                    }
                #else
                    if (!g_mainThreadControl.m_activeBuffer) {
                        #if !CAUTIOUS_RANGE_CHECK
                            g_targetBounds.span = 0;
                        #else
                            g_targetBounds.minimum_address = UINTPTR_MAX;
                            g_targetBounds.maximum_address = 0;
                        #endif
                        return;
                    }

                    const BufferInterface& r = *(g_mainThreadControl.m_activeBuffer);
                    minAddress = r.initial();
                    maxAddress = r.final();
                #endif

                g_targetBounds.minimum_address = minAddress;
                #if !CAUTIOUS_RANGE_CHECK
                    g_targetBounds.span = maxAddress - minAddress;
                #else
                    g_targetBounds.maximum_address = maxAddress;
                #endif
            }
        #else
            VOID SyncBounds() { //TODO: make thread-safe?
                #if MULTIPLE_ACTIVE_BUFFERS
                    if (g_mainThreadControl.m_activeBuffers.empty()) {
                        g_targetBounds.span = 0; // (ea - g_min_addr) < 0 is always false for unsigned ADDRINT
                        return;
                    }
                #else
                    if (!g_mainThreadControl.m_activeBuffer) {
                        g_targetBounds.span = 0; // (ea - g_min_addr) < 0 is always false for unsigned ADDRINT
                        return;
                    }
                #endif

                #if MULTIPLE_ACTIVE_BUFFERS
                    g_targetBounds.minimum_address = g_mainThreadControl.m_activeBuffers.cbegin()->first.initial();
                    const ADDRINT finalAddress = g_mainThreadControl.m_activeBuffers.rbegin()->first.final(); //rbegin is the lastElement
                #else
                    const BufferInterface& r = *(g_mainThreadControl.m_activeBuffer);
                    g_targetBounds.minimum_address = r.initial();
                    const ADDRINT finalAddress = r.final();
                #endif
                
                #if !CAUTIOUS_RANGE_CHECK
                    g_span = finalAddress - g_targetBounds.minimum_address;
                #else
                    g_targetBounds.maximum_address = finalAddress;
                #endif
            }
        #endif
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

    VOID disable_access_instrumentation() {
        SET_ACCESS_INSTRUMENTATION_STATUS(false)
    }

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

        if (!TargetInstrumentation::g_disableOverallMemCount) {
            g_layerTrie.FlushOverall(g_accessCounter);
        }
        #if BUFFERS_LAYERED_COUNTER
            if (!TargetInstrumentation::g_disableTargetMemCount) {
                g_layerTrie.FlushBuffers(g_buffersAccessCounter);
            }
        #endif

        g_layerTrie.StartLevel(level);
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

        if (!TargetInstrumentation::g_disableOverallMemCount) {
            g_layerTrie.FlushOverall(g_accessCounter);
        }
        #if BUFFERS_LAYERED_COUNTER
            if (!TargetInstrumentation::g_disableTargetMemCount) {
                g_layerTrie.FlushBuffers(g_buffersAccessCounter);
            }
        #endif

        g_layerTrie.EndLevel();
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
                bool& wasRemoved)
            {
                const EntryRange range(start, end);
                for (auto it = tc.m_activeBuffers.begin(); it != tc.m_activeBuffers.end(); ++it) {
                    if (it->range.IsEqual(range)) {
                        const bool retired = it->buffer->RetireBuffer(giveAwayRecords);
                        if (!conditionalErase || retired) {
                            *it = tc.m_activeBuffers.back();
                            tc.m_activeBuffers.pop_back();
                            wasRemoved = true;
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
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
        bool boundsChanged = false;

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
                    approxBuffer->ReactivateBuffer(g_currentPeriod); // reactivates to signal that one more thread is using it
                    InsertActive(localThread, start_address, end_address, approxBuffer, localHint);
                    boundsChanged = true;
                } else {
                    std::cout << "ApproxSS Warning: approximate buffer (id: " << bufferId << ") already active in thread " << threadId << ". Ignoring addition request." << std::endl;
                }
            }
        #endif

        if (boundsChanged) {
            PintoolControl::SyncBounds();
        }

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)

        #if ENABLE_FAST_READ_SKIP
            ReArmActiveBuffers(g_mainThreadControl);
        #endif
    }

    VOID remove_approx(
        IF_PIN_LOCKED_COMMA(const THREADID threadId)
        const ADDRINT start_address,
        const ADDRINT end_address,
        const bool giveAwayRecords)
    {
        #if ENABLE_FAST_READ_SKIP
            FastReadSkip::SyncAndDisarmAll();
        #endif

        ThreadControl& mainThread = PintoolControl::g_mainThreadControl;
        bool boundsChanged = false;

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

        #if PIN_LOCKED
            {
                ThreadControl& localThread = *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
                if (!RetireAndEraseActive(localThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/false, boundsChanged)) {
                    std::cout << "ApproxSS Warning: approximate buffer not found for removal in thread " << threadId << ". Ignoring request." << std::endl;
                }
            }
        #endif

        const bool foundMain = RetireAndEraseActive(mainThread, start_address, end_address, giveAwayRecords, /*conditionalErase=*/true, boundsChanged);
        #if !PIN_LOCKED
            if (!foundMain) {
                std::cout << "ApproxSS Warning: approximate buffer [" << (size_t)start_address << "; " << (size_t)end_address << "] not found for removal. Ignoring request." << std::endl;
            }
        #else
            (void)foundMain;
        #endif

        if (boundsChanged) {
            PintoolControl::SyncBounds();
        }

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)

        #if ENABLE_FAST_READ_SKIP
            ReArmActiveBuffers(g_mainThreadControl); //TODO: retest improvements later 
        #endif
    }

}