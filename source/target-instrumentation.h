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
    extern REG g_versionReg;

	VOID Routine(const RTN rtn, VOID* v);
	VOID Trace(TRACE trace, VOID* v);

}

#endif /*TARGET_INSTRUMENTATION_H*/