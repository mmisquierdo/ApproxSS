#ifndef ACCESS_HANDLER_H
#define ACCESS_HANDLER_H

#include "approx-globals.h"
#include "thread-control.h"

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
}

#endif /* ACCESS_HANDLER_H */