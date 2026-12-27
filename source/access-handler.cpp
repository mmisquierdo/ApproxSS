#include "access-handler.h"
#include "pintool-control.h"

namespace TargetInstrumentation {
    extern bool g_disableOverallMemCount;
}

namespace AccessHandler {

    static const ThreadControl& GetInterestThreadControl(IF_PIN_LOCKED(const THREADID threadId)) {
        #if PIN_LOCKED
            return *(static_cast<ThreadControl*>(PIN_GetThreadData(g_tlsKey, threadId)));
        #else
            return PintoolControl::g_mainThreadControl;
        #endif
    }

    using ForwardHandlerFn = void (BufferInterface::*)(const ADDRINT, const UINT32, const bool IF_COMMA_PIN_LOCKED(const bool));

    [[gnu::always_inline]] static inline BufferInterface* FindActiveBuffer(const ThreadControl& mainThread, const ADDRINT accessedAddress) noexcept {
    #if MULTIPLE_ACTIVE_BUFFERS
        #if VECTOR_LOOKUP
            for (const ActiveBufferEntry& entry : mainThread.m_activeBuffers) {
                if (__builtin_expect(entry.range.Contains(accessedAddress), 0)) {
                    return entry.buffer;
                }
            }
            return nullptr;
        #else
            const auto it = mainThread.m_activeBuffers.find(accessedAddress);
            return (it != mainThread.m_activeBuffers.cend()) ? it->second : nullptr;
        #endif
    #else
        BufferInterface* const activeBuffer = mainThread.m_activeBuffer;
        if (activeBuffer != nullptr && activeBuffer->DoesIntersectWith(accessedAddress)) {
            return activeBuffer;
        }
        return nullptr;
    #endif
    }

    template <ForwardHandlerFn Function>
    VOID CheckAndForward(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes IF_COMMA_BUFFER_LAYERED(const size_t accessType)) {
        const ThreadControl& mainThread = PintoolControl::g_mainThreadControl;

        #if PIN_LOCKED
            if (!mainThread.HasActiveBuffer()) {
                return;
            }
            PIN_GetLock(&g_pinLock, -1);
        #endif

        BufferInterface* const approxBuffer = FindActiveBuffer(mainThread, accessedAddress);
        if (__builtin_expect(approxBuffer != nullptr, 0)) {
            const ThreadControl& interestControl = AccessHandler::GetInterestThreadControl(IF_PIN_LOCKED(threadId));

            #if ENABLE_FAST_READ_SKIP
                FastReadSkip::SyncAndDisarmForAccess(approxBuffer);
            #endif

            #if BUFFERS_LAYERED_COUNTER
                g_buffersAccessCounter[accessType] += accessSizeInBytes;
            #endif

            (approxBuffer->*Function)(
                accessedAddress,
                accessSizeInBytes,
                interestControl.isThreadInjectionEnabled()
                IF_COMMA_PIN_LOCKED(interestControl.IsPresent(accessedAddress)));
        }

        #if PIN_LOCKED
            PIN_ReleaseLock(&g_pinLock);
        #endif
    }

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryReadSIMD(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes) {
        #if ENABLE_READ_THEN_STATS
            ++g_readStats.simdCalls;
            #if MULTIPLE_ACTIVE_BUFFERS
                const size_t activeBucket = ActiveBucket(PintoolControl::g_mainThreadControl.m_activeBuffers.size());
            #else
                const size_t activeBucket = ActiveBucket(1);
            #endif
            if (FindActiveBuffer(PintoolControl::g_mainThreadControl, accessedAddress) == nullptr) {
                ++g_readStats.simdNullptr;
                ++g_readStats.nullptrByActive[activeBucket];
            } else {
                ++g_readStats.simdHitByActive[activeBucket];
            }
        #endif

        CheckAndForward<&BufferInterface::HandleMemoryReadSIMD>(IF_PIN_LOCKED_COMMA(threadId) accessedAddress, accessSizeInBytes IF_COMMA_BUFFER_LAYERED(AccessTypes::Read));
    }

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryRead(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes) {
        #if ENABLE_READ_THEN_STATS
            ++g_readStats.scalarCalls;
            #if MULTIPLE_ACTIVE_BUFFERS
                const size_t activeBucket = ActiveBucket(PintoolControl::g_mainThreadControl.m_activeBuffers.size());
            #else
                const size_t activeBucket = ActiveBucket(1);
            #endif
            if (FindActiveBuffer(PintoolControl::g_mainThreadControl, accessedAddress) == nullptr) {
                ++g_readStats.scalarNullptr;
                ++g_readStats.nullptrByActive[activeBucket];
            } else {
                ++g_readStats.scalarHitByActive[activeBucket];
            }
        #endif

         CheckAndForward<&BufferInterface::HandleMemoryReadSingleElementSafe>(IF_PIN_LOCKED_COMMA(threadId) accessedAddress, accessSizeInBytes IF_COMMA_BUFFER_LAYERED(AccessTypes::Read));
    }

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryWriteSIMD(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes) {
        CheckAndForward<&BufferInterface::HandleMemoryWriteSIMD>(IF_PIN_LOCKED_COMMA(threadId) accessedAddress, accessSizeInBytes IF_COMMA_BUFFER_LAYERED(AccessTypes::Write));
    }

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryWrite(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes) {
        CheckAndForward<&BufferInterface::HandleMemoryWriteSingleElementSafe>(IF_PIN_LOCKED_COMMA(threadId) accessedAddress, accessSizeInBytes IF_COMMA_BUFFER_LAYERED(AccessTypes::Write));
    }

    using ScatteredHandlerFn = void (BufferInterface::*)(IMULTI_ELEMENT_OPERAND const* const, const bool IF_COMMA_PIN_LOCKED(const bool));

    template <ScatteredHandlerFn Function>
    VOID CheckAndForwardScattered(IF_PIN_LOCKED_COMMA(const THREADID threadId) IMULTI_ELEMENT_OPERAND const* const memOpInfo IF_COMMA_BUFFER_LAYERED(const size_t accessType)) {
        const ThreadControl& mainThread = PintoolControl::g_mainThreadControl;

    #if ENABLE_FAST_READ_SKIP
        FastReadSkip::SyncAndDisarmAll();
    #endif

        // Bail out before any virtual calls on IMULTI_ELEMENT_OPERAND
    #if PIN_LOCKED
        if (!mainThread.HasActiveBuffer()) {return;}
    #elif MULTIPLE_ACTIVE_BUFFERS
        if (mainThread.m_activeBuffers.empty()) {return;}
    #else
        if (mainThread.m_activeBuffer == nullptr) {return;}
    #endif

        const UINT32 numElements = memOpInfo->NumOfElements();
        if (__builtin_expect(numElements == 0, 0)) {
            return;
        }

        const ADDRINT accessedAddress = memOpInfo->ElementAddress(0);

        IF_PIN_LOCKED(PIN_GetLock(&g_pinLock, -1);)

        if (BufferInterface* const approxBuffer = FindActiveBuffer(mainThread, accessedAddress)) {
            const ThreadControl& interestControl = AccessHandler::GetInterestThreadControl(IF_PIN_LOCKED(threadId));

            (approxBuffer->*Function)(memOpInfo,interestControl.isThreadInjectionEnabled()IF_COMMA_PIN_LOCKED(interestControl.IsPresent(accessedAddress)));

        #if BUFFERS_LAYERED_COUNTER
            g_buffersAccessCounter[accessType] += static_cast<size_t>(numElements) * memOpInfo->ElementSize(0);
        #endif
        }

        IF_PIN_LOCKED(PIN_ReleaseLock(&g_pinLock);)
    }

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryReadScattered(IF_PIN_LOCKED_COMMA(const THREADID threadId) IMULTI_ELEMENT_OPERAND const * const memOpInfo) {
        if (!TargetInstrumentation::g_disableOverallMemCount) {
            g_accessCounter[AccessTypes::Read] += memOpInfo->NumOfElements() * memOpInfo->ElementSize(0);
        }
        CheckAndForwardScattered<&BufferInterface::HandleMemoryReadScattered>(IF_PIN_LOCKED_COMMA(threadId) memOpInfo IF_COMMA_BUFFER_LAYERED(AccessTypes::Read));
    }

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryWriteScattered(IF_PIN_LOCKED_COMMA(const THREADID threadId) IMULTI_ELEMENT_OPERAND const * const memOpInfo) {
        if (!TargetInstrumentation::g_disableOverallMemCount) {
            g_accessCounter[AccessTypes::Write] += memOpInfo->NumOfElements() * memOpInfo->ElementSize(0);
        }
        CheckAndForwardScattered<&BufferInterface::HandleMemoryWriteScattered>(IF_PIN_LOCKED_COMMA(threadId) memOpInfo IF_COMMA_BUFFER_LAYERED(AccessTypes::Write));
    }
}