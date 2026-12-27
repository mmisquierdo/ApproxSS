#pragma once
#include <cstddef>
#include <cstdint>

#define ENABLE_READ_THEN_STATS 1

#if ENABLE_READ_THEN_STATS
struct ReadThenStats {
	uint64_t simdCalls   = 0;
	uint64_t scalarCalls = 0;
	uint64_t simdNullptr   = 0;
	uint64_t scalarNullptr = 0;

	uint64_t nullptrByActive[4]   = {0, 0, 0, 0};
	uint64_t simdHitByActive[4]   = {0, 0, 0, 0};
	uint64_t scalarHitByActive[4] = {0, 0, 0, 0};

	uint64_t simdPrecise        = 0;
	uint64_t scalarPrecise      = 0;
	uint64_t simdNotInjecting   = 0;
	uint64_t simdDirtyOverlap   = 0;
	uint64_t simdDirtyNoOverlap = 0;
	uint64_t simdClean          = 0;

	uint64_t tryArmDirty      = 0;
	uint64_t tryArmZeroBudget = 0;
	uint64_t tryArmArmed      = 0;

	uint64_t addApproxCalls   = 0;
	uint64_t addByActive[4]   = {0, 0, 0, 0};
	size_t   maxActiveBuffers = 0;
};

inline ReadThenStats g_readStats;

inline size_t ActiveBucket() {
    #if MULTIPLE_ACTIVE_BUFFERS
        const size_t count = PintoolControl::g_mainThreadControl.m_activeBuffers.size();
    #else
        const size_t count = 1;
    #endif

	return (count >= 3) ? 3 : count;
}
#endif