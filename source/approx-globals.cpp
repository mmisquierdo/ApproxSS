#include "approx-globals.h"

// --- Global Variable Definitions (Memory Allocation) ---
//std::vector<int64_t> g_levels;
//int64_t g_sequenceHash = 0;
//std::stack<int64_t> g_layerHashes;
//LayeredAccess g_layeredAccesses;
AccessLayerTrie g_layerTrie;
AccessCounter g_accessCounter{0};

uint64_t g_injectionCalls = 0;
int64_t g_currentPeriod = 0;

AccessLayerTrie g_accessLayerTrie;

#if BUFFERS_LAYERED_COUNTER
    //LayeredAccess g_buffersLayeredAccesses;
    AccessCounter g_buffersAccessCounter{0};
#endif

#if PIN_LOCKED
    PIN_LOCK g_pinLock;
    TLS_KEY g_tlsKey = INVALID_TLS_KEY;
#endif

#if NARROW_ACCESS_INSTRUMENTATION
    bool IsInstrumentationActive = false;
#endif

InjectorConfigurationMap g_injectorConfigurations;
ConsumptionProfileMap g_consumptionProfiles;