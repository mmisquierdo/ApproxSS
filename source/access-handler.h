#ifndef ACCESS_HANDLER_H
#define ACCESS_HANDLER_H

#include "approx-globals.h"
#include "thread-control.h"


namespace PintoolControl {
    extern ThreadControl g_mainThreadControl;
}

namespace AccessHandler {
    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryReadSIMD(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes);
    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryRead(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes);
    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryWriteSIMD(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes);
    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryWrite(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT accessedAddress, const UINT32 accessSizeInBytes);

    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryReadScattered(IF_PIN_LOCKED_COMMA(const THREADID threadId) IMULTI_ELEMENT_OPERAND const * const memOpInfo);
    VOID PIN_FAST_ANALYSIS_CALL HandleMemoryWriteScattered(IF_PIN_LOCKED_COMMA(const THREADID threadId) IMULTI_ELEMENT_OPERAND const * const memOpInfo);

    [[gnu::always_inline]] static inline VOID AddTotalReadBytes(IF_PIN_LOCKED_COMMA(const THREADID threadId) const UINT32 size) noexcept {
        g_accessCounter[AccessTypes::Read] += size;
    }

    [[gnu::always_inline]] static inline VOID AddTotalWriteBytes(IF_PIN_LOCKED_COMMA(const THREADID threadId) const UINT32 size) noexcept {
        g_accessCounter[AccessTypes::Write] += size;
    }

    #if ENABLE_FAST_READ_SKIP
        inline void CommitFastReadSkip(ApproximateBufferArrayRecord* const approxBuffer, const uint64_t consumedBytes, const uint64_t consumedElems) {
            const ThreadControl& mainThread = PintoolControl::g_mainThreadControl; //cant be used with PIN_LOCKED either way

            #if BUFFERS_LAYERED_COUNTER
                g_buffersAccessCounter[AccessTypes::Read] += consumedBytes;
            #endif

            approxBuffer->CommitFastReadSkip(consumedBytes, consumedElems, mainThread.isThreadInjectionEnabled());
        }
    #endif
}

#endif /* ACCESS_HANDLER_H */