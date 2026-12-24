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

    struct alignas(64) TargetBounds {
        ADDRINT minimum_address = UINTPTR_MAX;
        #if !CAUTIOUS_RANGE_CHECK
            ADDRINT span = 0;
        #else
            ADDRINT maximum_address = 0;
        #endif
    };

    extern TargetBounds g_targetBounds;
        
    VOID SyncBounds();

    VOID enable_global_injection(IF_PIN_LOCKED(const THREADID threadId));
    VOID disable_global_injection(IF_PIN_LOCKED(const THREADID threadId));
    VOID disable_access_instrumentation();
    VOID start_level(IF_PIN_LOCKED_COMMA(const THREADID threadId) const int64_t level);
    VOID end_level(IF_PIN_LOCKED(const THREADID threadId));
    VOID next_period(const bool isLinearIncrement, const int64_t orNewSetValue);
    VOID add_approx(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT start_address, const ADDRINT end_address, const int64_t bufferId, const int64_t configurationId, const size_t dataSizeInBytes, const bool isPrecise);
    VOID remove_approx(IF_PIN_LOCKED_COMMA(const THREADID threadId) const ADDRINT start_address, const ADDRINT end_address, const bool giveAwayRecords);

    #if PIN_LOCKED
        VOID ThreadStart(const THREADID threadId, CONTEXT * ctxt, const INT32 flags, VOID * v);
        VOID ThreadFini(const THREADID threadId, CONTEXT const * const ctxt, const INT32 code, VOID * v);
    #endif
}

#include "target-instrumentation.h"


#endif /* PINTOOL_CONTROL_H */