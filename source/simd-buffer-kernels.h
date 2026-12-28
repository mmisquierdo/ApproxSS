#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace SimdBufferKernels {

    struct DirtySpan {
        uint32_t start;
        uint32_t len;
    };

    using BackupMaskKernelFn = void (*)(
        uint8_t* __restrict__ data,
        uint8_t* __restrict__ backups,
        uint8_t* __restrict__ records,
        size_t numElements,
        uint8_t lsbMask,
        uint64_t packedSizes) noexcept;

    using RestoreSpansKernelFn = void (*)(
        const std::vector<DirtySpan>& spans,
        uint8_t* baseAddr,
        const uint8_t* __restrict__ backups,
        uint8_t* __restrict__ recBytes,
        size_t dataSize,
        size_t minBackup) noexcept;

    BackupMaskKernelFn   SelectBackupMaskKernel(size_t dataSize, size_t minBackup) noexcept;
    RestoreSpansKernelFn SelectRestoreSpansKernel(size_t dataSize, size_t minBackup) noexcept;

} // namespace SimdBufferKernels