#ifndef PINTOOL_CONTROL_H
#define PINTOOL_CONTROL_H

#include "approx-globals.h"
#include "thread-control.h"
#include "general-buffer-table.h"

namespace PintoolControl {
    extern GeneralBufferTable g_generalBuffers;
    extern ThreadControl g_mainThreadControl;

    #if PIN_LOCKED 
        extern ThreadControlMap threadControlMap;  
    #endif

    VOID enable_global_injection(IF_PIN_LOCKED(const THREADID threadId));
    VOID disable_global_injection(IF_PIN_LOCKED(const THREADID threadId));
    VOID start_level(IF_PIN_LOCKED_COMMA(const THREADID threadId) const int64_t level);
    VOID end_level(IF_PIN_LOCKED(const THREADID threadId));
    VOID next_period(const bool isLinearIncrement, const int64_t orNewSetValue);
    VOID add_approx(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT start_address, const ADDRINT end_address, const int64_t bufferId, const int64_t configurationId, const size_t dataSizeInBytes, const BufferMode bufferMode);
    VOID remove_approx(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT start_address, const ADDRINT end_address, const bool giveAwayRecords);

    #if PIN_LOCKED
        VOID ThreadStart(const THREADID threadId, CONTEXT * ctxt, const INT32 flags, VOID * v);
        VOID ThreadFini(const THREADID threadId, CONTEXT const * const ctxt, const INT32 code, VOID * v);
    #endif

    #if !PIN_LOCKED
        VOID PIN_FAST_ANALYSIS_CALL StartLevelFast();
        #if ENABLE_FAST_READ_SKIP
            ADDRINT PIN_FAST_ANALYSIS_CALL EndLevelFastIf();
            VOID    PIN_FAST_ANALYSIS_CALL EndLevelFastThen();
        #else
            VOID PIN_FAST_ANALYSIS_CALL EndLevelFast();
        #endif
    #endif

    #if ENABLE_PASSIVE_INJECTION
        VOID mark_time(IF_PIN_LOCKED_COMMA(const THREADID threadId) const uint64_t elapsedTime, const bool isPreciseTime);
        VOID promote_approx(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT start_address, const ADDRINT end_address, const BufferMode targetMode);
        VOID demote_approx(IF_PIN_LOCKED_COMMA(const THREADID threadId)  const ADDRINT start_address, const ADDRINT end_address, const BufferMode targetMode);
    #else
        #if !ENABLE_PASSIVE_INJECTION
            static inline void WarnPassiveDisabledOnce(bool& warnedFlag, const char* const context) {
                if (__builtin_expect(!warnedFlag, 0)) {
                    if (!warnedFlag) {
                        warnedFlag = true;
                        std::cout << "ApproxSS Warning: " << context
                                << ", but passive injection is disabled in current compilation. "
                                << "Ignoring passive behavior. Revise \"compiling-options.h\"."
                                << std::endl;
                    }
                }
            }
        #endif

        VOID mark_time_disabled();
        VOID promote_approx_disabled(); 
        VOID demote_approx_disabled();
    #endif
}

#include "target-instrumentation.h"


#endif /* PINTOOL_CONTROL_H */