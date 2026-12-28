#include "simd-buffer-kernels.h"
#include "approximate-buffer-array-record.h"

#include <array>
#include <cstring>

#if defined(__AVX2__)
	#include <immintrin.h>
#elif defined(__SSSE3__)
	#include <tmmintrin.h>
#elif defined(__SSE2__)
	#include <emmintrin.h>
#endif

#if defined(__GNUC__) && !defined(__clang__)
	#define APPROXSS_NO_LOOP_DIST [[gnu::optimize("no-tree-loop-distribute-patterns")]]
#else
	#define APPROXSS_NO_LOOP_DIST
#endif

namespace SimdBufferKernels {
    namespace {

    static_assert(sizeof(InjectionRecord) == 1, "SIMD buffer kernels assume 1-byte InjectionRecord");
    static_assert(ErrorStatus::None == 0, "SIMD buffer kernels assume ErrorStatus::None == 0");

    template <size_t K>
    constexpr uint32_t AllOnesMask() noexcept {
        static_assert(K >= 1 && K <= 32, "K must fit in uint32_t");
        if constexpr (K == 32) {
            return 0xFFFFFFFFu;
        } else {
            return (uint32_t{1} << K) - 1u;
        }
    }

    #if LSB_DROPPING
    #if defined(__SSE2__)
    template <size_t DataSize>
    [[gnu::always_inline]] inline __m128i MakeLSBMask128(const uint8_t lsbMask) noexcept {
        if constexpr (DataSize == 1) {
            return _mm_set1_epi8(static_cast<char>(lsbMask));
        } else if constexpr (DataSize == 2) {
            return _mm_set1_epi16(static_cast<short>(0xFF00u | lsbMask));
        } else if constexpr (DataSize == 4) {
            return _mm_set1_epi32(static_cast<int>(0xFFFFFF00u | lsbMask));
        } else {
            return _mm_set1_epi64x(static_cast<long long>(0xFFFFFFFFFFFFFF00ULL | lsbMask));
        }
    }
    #endif

    #if defined(__AVX2__)
    template <size_t DataSize>
    [[gnu::always_inline]] inline __m256i MakeLSBMask256(const uint8_t lsbMask) noexcept {
        if constexpr (DataSize == 1) {
            return _mm256_set1_epi8(static_cast<char>(lsbMask));
        } else if constexpr (DataSize == 2) {
            return _mm256_set1_epi16(static_cast<short>(0xFF00u | lsbMask));
        } else if constexpr (DataSize == 4) {
            return _mm256_set1_epi32(static_cast<int>(0xFFFFFF00u | lsbMask));
        } else {
            return _mm256_set1_epi64x(static_cast<long long>(0xFFFFFFFFFFFFFF00ULL | lsbMask));
        }
    }
    #endif
    #endif // LSB_DROPPING

    template <size_t K>
    [[gnu::always_inline]] inline void FillRecordBytes(uint8_t* const dst, const uint8_t val) noexcept {
        if constexpr (K == 32) {
            #if defined(__AVX2__)
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(dst), _mm256_set1_epi8(static_cast<char>(val)));
            #elif defined(__SSE2__)
                const __m128i v = _mm_set1_epi8(static_cast<char>(val));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), v);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 16), v);
            #else
                std::memset(dst, val, 32);
            #endif
        } else if constexpr (K == 16) {
            #if defined(__SSE2__)
                _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), _mm_set1_epi8(static_cast<char>(val)));
            #else
                std::memset(dst, val, 16);
            #endif
        } else if constexpr (K == 8) {
            const uint64_t w = static_cast<uint64_t>(val) * 0x0101010101010101ULL;
            std::memcpy(dst, &w, 8);
        } else if constexpr (K == 4) {
            const uint32_t w = static_cast<uint32_t>(val) * 0x01010101u;
            std::memcpy(dst, &w, 4);
        } else if constexpr (K == 2) {
            dst[0] = val;
            dst[1] = val;
        } else {
            std::memset(dst, val, K);
        }
    }

    template <size_t K>
    [[gnu::always_inline]] inline uint32_t RecordZeroMask(const uint8_t* const rec) noexcept {
        if constexpr (K == 32) {
            #if defined(__AVX2__)
                return static_cast<uint32_t>(_mm256_movemask_epi8(
                    _mm256_cmpeq_epi8(
                        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(rec)),
                        _mm256_setzero_si256())));
            #endif
        } else if constexpr (K == 16) {
            #if defined(__SSE2__)
                return static_cast<uint32_t>(_mm_movemask_epi8(
                    _mm_cmpeq_epi8(
                        _mm_loadu_si128(reinterpret_cast<const __m128i*>(rec)),
                        _mm_setzero_si128())));
            #endif
        } else if constexpr (K == 8) {
            #if defined(__SSE2__)
                return static_cast<uint32_t>(_mm_movemask_epi8(
                    _mm_cmpeq_epi8(
                        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(rec)),
                        _mm_setzero_si128()))) & 0xFFu;
            #endif
        } else if constexpr (K == 4) {
            #if defined(__SSE2__)
                uint32_t w;
                std::memcpy(&w, rec, 4);
                return static_cast<uint32_t>(_mm_movemask_epi8(
                    _mm_cmpeq_epi8(
                        _mm_cvtsi32_si128(static_cast<int>(w)),
                        _mm_setzero_si128()))) & 0xFu;
            #endif
        } else if constexpr (K == 2) {
            return (rec[0] == 0 ? 1u : 0u) | (rec[1] == 0 ? 2u : 0u);
        }

        uint32_t mask = 0;
        for (size_t k = 0; k < K; ++k) {
            if (rec[k] == 0) {
                mask |= (uint32_t{1} << k);
            }
        }
        return mask;
    }

    // -----------------------------------------------------------------------------
    // Compile-time .rodata Shuffle & Keep Tables (zero stack usage)
    // -----------------------------------------------------------------------------

    #if defined(__SSE2__)
    template <size_t DataSize, size_t MinBackup>
    constexpr std::array<uint8_t, 16> MakeKeepMaskTable() noexcept {
        constexpr size_t kElems16 = 16 / DataSize;
        std::array<uint8_t, 16> m{};
        for (size_t e = 0; e < kElems16; ++e) {
            for (size_t b = 0; b < DataSize; ++b) {
                m[e * DataSize + b] = (b < MinBackup) ? 0x00u : 0xFFu;
            }
        }
        return m;
    }

    template <size_t DataSize, size_t MinBackup>
    alignas(16) constexpr std::array<uint8_t, 16> kKeepMaskTable = MakeKeepMaskTable<DataSize, MinBackup>();

    template <size_t DataSize, size_t MinBackup>
    [[gnu::always_inline]] inline __m128i LoadKeepMask128() noexcept {
        return _mm_load_si128(reinterpret_cast<const __m128i*>(kKeepMaskTable<DataSize, MinBackup>.data()));
    }
    #endif

    #if defined(__SSSE3__)
    #if LSB_DROPPING
    template <size_t DataSize, size_t MinBackup>
    constexpr std::array<uint8_t, 16> MakePackShuffleTable() noexcept {
        constexpr size_t kElems16 = 16 / DataSize;
        std::array<uint8_t, 16> s{};
        for (size_t i = 0; i < 16; ++i) {
            s[i] = 0x80u;
        }
        size_t out = 0;
        for (size_t e = 0; e < kElems16; ++e) {
            for (size_t b = 0; b < MinBackup; ++b) {
                s[out++] = static_cast<uint8_t>(e * DataSize + b);
            }
        }
        return s;
    }

    template <size_t DataSize, size_t MinBackup>
    alignas(16) constexpr std::array<uint8_t, 16> kPackShuffleTable = MakePackShuffleTable<DataSize, MinBackup>();

    template <size_t DataSize, size_t MinBackup>
    [[gnu::always_inline]] inline __m128i LoadPackShuffle128() noexcept {
        return _mm_load_si128(reinterpret_cast<const __m128i*>(kPackShuffleTable<DataSize, MinBackup>.data()));
    }

    #if defined(__AVX2__)
    template <size_t DataSize, size_t MinBackup>
    [[gnu::always_inline]] inline __m256i LoadPackShuffle256() noexcept {
        return _mm256_broadcastsi128_si256(
            *reinterpret_cast<const __m128i*>(kPackShuffleTable<DataSize, MinBackup>.data()));
    }
    #endif

    template <size_t N>
    [[gnu::always_inline]] inline void StoreLowBytes128(uint8_t* const dst, const __m128i v) noexcept {
        static_assert(N >= 1 && N <= 16);
        if constexpr (N == 16) {
            _mm_storeu_si128(reinterpret_cast<__m128i*>(dst), v);
        } else if constexpr (N == 8) {
            _mm_storel_epi64(reinterpret_cast<__m128i*>(dst), v);
        } else if constexpr (N == 4) {
            const uint32_t x = static_cast<uint32_t>(_mm_cvtsi128_si32(v));
            std::memcpy(dst, &x, 4);
        } else if constexpr (N == 2) {
            const uint16_t x = static_cast<uint16_t>(_mm_cvtsi128_si32(v));
            std::memcpy(dst, &x, 2);
        } else {
            alignas(16) uint8_t tmp[16];
            _mm_store_si128(reinterpret_cast<__m128i*>(tmp), v);
            std::memcpy(dst, tmp, N);
        }
    }
    #endif // LSB_DROPPING

    template <size_t DataSize, size_t MinBackup>
    constexpr std::array<uint8_t, 16> MakeUnpackShuffleTable() noexcept {
        constexpr size_t kElems16 = 16 / DataSize;
        std::array<uint8_t, 16> s{};
        for (size_t e = 0; e < kElems16; ++e) {
            for (size_t b = 0; b < DataSize; ++b) {
                s[e * DataSize + b] = (b < MinBackup)
                    ? static_cast<uint8_t>(e * MinBackup + b)
                    : 0x80u;
            }
        }
        return s;
    }

    template <size_t DataSize, size_t MinBackup>
    alignas(16) constexpr std::array<uint8_t, 16> kUnpackShuffleTable = MakeUnpackShuffleTable<DataSize, MinBackup>();

    template <size_t DataSize, size_t MinBackup>
    [[gnu::always_inline]] inline __m128i LoadUnpackShuffle128() noexcept {
        return _mm_load_si128(reinterpret_cast<const __m128i*>(kUnpackShuffleTable<DataSize, MinBackup>.data()));
    }

    #if defined(__AVX2__)
    template <size_t DataSize, size_t MinBackup>
    [[gnu::always_inline]] inline __m256i LoadUnpackShuffle256() noexcept {
        return _mm256_broadcastsi128_si256(
            *reinterpret_cast<const __m128i*>(kUnpackShuffleTable<DataSize, MinBackup>.data()));
    }
    #endif

    template <size_t N>
    [[gnu::always_inline]] inline __m128i LoadLowBytes128(const uint8_t* const src) noexcept {
        static_assert(N >= 1 && N <= 16);
        if constexpr (N == 16) {
            return _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
        } else if constexpr (N == 8) {
            return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src));
        } else if constexpr (N == 4) {
            uint32_t x;
            std::memcpy(&x, src, 4);
            return _mm_cvtsi32_si128(static_cast<int>(x));
        } else if constexpr (N == 2) {
            uint16_t x;
            std::memcpy(&x, src, 2);
            return _mm_cvtsi32_si128(static_cast<int>(x));
        } else {
            alignas(16) uint8_t tmp[16]{};
            std::memcpy(tmp, src, N);
            return _mm_load_si128(reinterpret_cast<const __m128i*>(tmp));
        }
    }
    #endif // __SSSE3__

    // -----------------------------------------------------------------------------
    // Backup + LSB-Mask Kernels (compiled only when LSB_DROPPING != 0)
    // -----------------------------------------------------------------------------
    #if LSB_DROPPING

    template <size_t DataSize>
    APPROXSS_NO_LOOP_DIST void BackupAndMaskContiguous(
        uint8_t* const __restrict__ data,
        uint8_t* const __restrict__ backups,
        uint8_t* const __restrict__ records,
        const size_t numElements,
        const uint8_t lsbMask,
        const uint64_t /*packedSizes*/) noexcept
    {
        static_assert(DataSize == 1 || DataSize == 2 || DataSize == 4 || DataSize == 8);
        constexpr size_t kElems32 = 32 / DataSize;
        constexpr size_t kElems16 = 16 / DataSize;

        #if defined(__AVX2__)
        if (__builtin_expect(numElements == kElems32, 1)) {
            const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data));
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(backups), v);
            _mm256_storeu_si256(reinterpret_cast<__m256i*>(data), _mm256_and_si256(v, MakeLSBMask256<DataSize>(lsbMask)));
            FillRecordBytes<kElems32>(records, ErrorStatus::LSBDrop);
            return;
        }
        #endif

        #if defined(__SSE2__)
        if (__builtin_expect(numElements == kElems16, 1)) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(backups), v);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(data), _mm_and_si128(v, MakeLSBMask128<DataSize>(lsbMask)));
            FillRecordBytes<kElems16>(records, ErrorStatus::LSBDrop);
            return;
        }
        #endif

        size_t i = 0;

        #if defined(__AVX2__)
        if (numElements >= kElems32) {
            const __m256i mask256 = MakeLSBMask256<DataSize>(lsbMask);
            for (; i + kElems32 <= numElements; i += kElems32) {
                const size_t byteOff = i * DataSize;
                const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + byteOff));
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(backups + byteOff), v);
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(data + byteOff), _mm256_and_si256(v, mask256));
                FillRecordBytes<kElems32>(records + i, ErrorStatus::LSBDrop);
            }
            if (i == numElements) {
                return;
            }
        }
        #endif

        #if defined(__SSE2__)
        if (i + kElems16 <= numElements) {
            const __m128i mask128 = MakeLSBMask128<DataSize>(lsbMask);
            for (; i + kElems16 <= numElements; i += kElems16) {
                const size_t byteOff = i * DataSize;
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + byteOff));
                _mm_storeu_si128(reinterpret_cast<__m128i*>(backups + byteOff), v);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(data + byteOff), _mm_and_si128(v, mask128));
                FillRecordBytes<kElems16>(records + i, ErrorStatus::LSBDrop);
            }
            if (i == numElements) {
                return;
            }
        }
        #endif

        for (; i < numElements; ++i) {
            uint8_t* const elemPtr = data + i * DataSize;
            std::memcpy(backups + i * DataSize, elemPtr, DataSize);
            elemPtr[0] &= lsbMask;
            records[i]  = ErrorStatus::LSBDrop;
        }
    }

    template <size_t DataSize, size_t MinBackup>
    APPROXSS_NO_LOOP_DIST void BackupAndMaskStrided(
        uint8_t* const __restrict__ data,
        uint8_t* const __restrict__ backups,
        uint8_t* const __restrict__ records,
        const size_t numElements,
        const uint8_t lsbMask,
        const uint64_t /*packedSizes*/) noexcept
    {
        static_assert(DataSize == 2 || DataSize == 4 || DataSize == 8);
        static_assert(MinBackup >= 1 && MinBackup < DataSize);

        constexpr size_t kElems16  = 16 / DataSize;
        constexpr size_t kPacked16 = kElems16 * MinBackup;
        constexpr size_t kElems32  = 2 * kElems16;

        #if defined(__AVX2__)
        if constexpr (kPacked16 == 8 || kPacked16 == 4) {
            if (__builtin_expect(numElements == kElems32, 1)) {
                const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data));
                const __m256i p = _mm256_shuffle_epi8(v, LoadPackShuffle256<DataSize, MinBackup>());
                if constexpr (kPacked16 == 8) {
                    const __m256i merged = _mm256_permute4x64_epi64(p, 0xD8);
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(backups), _mm256_castsi256_si128(merged));
                } else {
                    const __m128i lo = _mm256_castsi256_si128(p);
                    const __m128i hi = _mm256_extracti128_si256(p, 1);
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(backups), _mm_unpacklo_epi32(lo, hi));
                }
                _mm256_storeu_si256(reinterpret_cast<__m256i*>(data), _mm256_and_si256(v, MakeLSBMask256<DataSize>(lsbMask)));
                FillRecordBytes<kElems32>(records, ErrorStatus::LSBDrop);
                return;
            }
        }
        #endif

        #if defined(__SSSE3__)
        if (__builtin_expect(numElements == kElems16, 1)) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
            const __m128i p = _mm_shuffle_epi8(v, LoadPackShuffle128<DataSize, MinBackup>());
            StoreLowBytes128<kPacked16>(backups, p);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(data), _mm_and_si128(v, MakeLSBMask128<DataSize>(lsbMask)));
            FillRecordBytes<kElems16>(records, ErrorStatus::LSBDrop);
            return;
        }
        #endif

        size_t i = 0;

        #if defined(__AVX2__)
        if constexpr (kPacked16 == 8 || kPacked16 == 4) {
            if (numElements >= kElems32) {
                const __m256i pack256 = LoadPackShuffle256<DataSize, MinBackup>();
                const __m256i mask256 = MakeLSBMask256<DataSize>(lsbMask);

                for (; i + kElems32 <= numElements; i += kElems32) {
                    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i * DataSize));
                    const __m256i p = _mm256_shuffle_epi8(v, pack256);

                    if constexpr (kPacked16 == 8) {
                        const __m256i merged = _mm256_permute4x64_epi64(p, 0xD8);
                        _mm_storeu_si128(
                            reinterpret_cast<__m128i*>(backups + i * MinBackup),
                            _mm256_castsi256_si128(merged));
                    } else {
                        const __m128i lo = _mm256_castsi256_si128(p);
                        const __m128i hi = _mm256_extracti128_si256(p, 1);
                        _mm_storel_epi64(
                            reinterpret_cast<__m128i*>(backups + i * MinBackup),
                            _mm_unpacklo_epi32(lo, hi));
                    }

                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i * DataSize), _mm256_and_si256(v, mask256));
                    FillRecordBytes<kElems32>(records + i, ErrorStatus::LSBDrop);
                }
                if (i == numElements) {
                    return;
                }
            }
        }
        #endif

        #if defined(__SSSE3__)
        if (i + kElems16 <= numElements) {
            const __m128i pack128 = LoadPackShuffle128<DataSize, MinBackup>();
            const __m128i mask128 = MakeLSBMask128<DataSize>(lsbMask);

            for (; i + kElems16 <= numElements; i += kElems16) {
                const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * DataSize));
                const __m128i p = _mm_shuffle_epi8(v, pack128);
                StoreLowBytes128<kPacked16>(backups + i * MinBackup, p);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(data + i * DataSize), _mm_and_si128(v, mask128));
                FillRecordBytes<kElems16>(records + i, ErrorStatus::LSBDrop);
            }
            if (i == numElements) {
                return;
            }
        }
        #elif defined(__SSE2__)
        if constexpr (DataSize == 2 && MinBackup == 1) {
            if (i + 8 <= numElements) {
                const __m128i loByteMask = _mm_set1_epi16(0x00FF);
                const __m128i mask128    = MakeLSBMask128<2>(lsbMask);
                for (; i + 8 <= numElements; i += 8) {
                    const __m128i v      = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 2));
                    const __m128i masked = _mm_and_si128(v, loByteMask);
                    _mm_storel_epi64(reinterpret_cast<__m128i*>(backups + i), _mm_packus_epi16(masked, masked));
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(data + i * 2), _mm_and_si128(v, mask128));
                    FillRecordBytes<8>(records + i, ErrorStatus::LSBDrop);
                }
                if (i == numElements) {
                    return;
                }
            }
        }
        #endif

        for (; i < numElements; ++i) {
            uint8_t* const elemPtr = data + i * DataSize;
            std::memcpy(backups + i * MinBackup, elemPtr, MinBackup);
            elemPtr[0] &= lsbMask;
            records[i]  = ErrorStatus::LSBDrop;
        }
    }

    void BackupAndMaskGeneric(
        uint8_t* const __restrict__ data,
        uint8_t* const __restrict__ backups,
        uint8_t* const __restrict__ records,
        const size_t numElements,
        const uint8_t lsbMask,
        const uint64_t packedSizes) noexcept
    {
        const size_t dataSize  = static_cast<size_t>(packedSizes >> 32);
        const size_t minBackup = static_cast<size_t>(packedSizes & 0xFFFFFFFFu);

        std::memset(records, ErrorStatus::LSBDrop, numElements);
        for (size_t i = 0; i < numElements; ++i) {
            uint8_t* const elemPtr = data + i * dataSize;
            HalfOpenRange::CopySmall(elemPtr, minBackup, backups + i * minBackup);
            elemPtr[0] &= lsbMask;
        }
    }

    #endif // LSB_DROPPING

    // -----------------------------------------------------------------------------
    // RetireBuffer Span-Restore Kernels (used for both LSB_DROPPING=0 and 1)
    // -----------------------------------------------------------------------------

    template <size_t DataSize>
    APPROXSS_NO_LOOP_DIST void RestoreSpansContiguous(
        const std::vector<DirtySpan>& spans,
        uint8_t* const baseAddr,
        const uint8_t* const __restrict__ backups,
        uint8_t* const __restrict__ recBytes,
        const size_t /*dataSize*/,
        const size_t /*minBackup*/) noexcept
    {
        static_assert(DataSize == 1 || DataSize == 2 || DataSize == 4 || DataSize == 8);
        constexpr size_t kElems32     = 32 / DataSize;
        constexpr size_t kElems16     = 16 / DataSize;
        constexpr uint32_t kAllZero32 = AllOnesMask<kElems32>();
        constexpr uint32_t kAllZero16 = AllOnesMask<kElems16>();

        auto restoreOne = [&](const size_t idx) noexcept {
            std::memcpy(baseAddr + idx * DataSize, backups + idx * DataSize, DataSize);
            recBytes[idx] = ErrorStatus::None;
        };

        for (const DirtySpan& span : spans) {
            size_t i         = span.start;
            const size_t end = i + span.len;

            if (span.len == 1) {
                if (recBytes[i] != ErrorStatus::None) {
                    restoreOne(i);
                }
                continue;
            }

            #if defined(__AVX2__)
            for (; i + kElems32 <= end; i += kElems32) {
                const uint32_t zmask = RecordZeroMask<kElems32>(recBytes + i);
                if (__builtin_expect(zmask == 0, 1)) {
                    const size_t byteOff = i * DataSize;
                    const __m256i b = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(backups + byteOff));
                    _mm256_storeu_si256(reinterpret_cast<__m256i*>(baseAddr + byteOff), b);
                    FillRecordBytes<kElems32>(recBytes + i, ErrorStatus::None);
                } else if (zmask != kAllZero32) {
                    uint32_t nz = zmask ^ kAllZero32;
                    while (nz != 0) {
                        restoreOne(i + static_cast<unsigned>(__builtin_ctz(nz)));
                        nz &= (nz - 1);
                    }
                }
            }
            #endif

            #if defined(__SSE2__)
            for (; i + kElems16 <= end; i += kElems16) {
                const uint32_t zmask = RecordZeroMask<kElems16>(recBytes + i);
                if (__builtin_expect(zmask == 0, 1)) {
                    const size_t byteOff = i * DataSize;
                    const __m128i b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(backups + byteOff));
                    _mm_storeu_si128(reinterpret_cast<__m128i*>(baseAddr + byteOff), b);
                    FillRecordBytes<kElems16>(recBytes + i, ErrorStatus::None);
                } else if (zmask != kAllZero16) {
                    uint32_t nz = zmask ^ kAllZero16;
                    while (nz != 0) {
                        restoreOne(i + static_cast<unsigned>(__builtin_ctz(nz)));
                        nz &= (nz - 1);
                    }
                }
            }
            #endif

            for (; i < end; ++i) {
                if (recBytes[i] != ErrorStatus::None) {
                    restoreOne(i);
                }
            }
        }
    }

    template <size_t DataSize, size_t MinBackup>
    APPROXSS_NO_LOOP_DIST void RestoreSpansStrided(
        const std::vector<DirtySpan>& spans,
        uint8_t* const baseAddr,
        const uint8_t* const __restrict__ backups,
        uint8_t* const __restrict__ recBytes,
        const size_t /*dataSize*/,
        const size_t /*minBackup*/) noexcept
    {
        static_assert(DataSize == 2 || DataSize == 4 || DataSize == 8);
        static_assert(MinBackup >= 1 && MinBackup < DataSize);

        constexpr size_t kElems16     = 16 / DataSize;
        constexpr size_t kPacked16    = kElems16 * MinBackup;
        constexpr size_t kElems32     = 2 * kElems16;
        constexpr uint32_t kAllZero16 = AllOnesMask<kElems16>();
        constexpr uint32_t kAllZero32 = AllOnesMask<kElems32>();

        #if defined(__SSE2__)
            [[maybe_unused]] const __m128i keep128 = LoadKeepMask128<DataSize, MinBackup>();
            [[maybe_unused]] const __m128i zero128 = _mm_setzero_si128();
        #endif
        #if defined(__SSSE3__)
            [[maybe_unused]] const __m128i unpack128 = LoadUnpackShuffle128<DataSize, MinBackup>();
        #endif
        #if defined(__AVX2__)
            [[maybe_unused]] const __m256i keep256   = _mm256_broadcastsi128_si256(keep128);
            [[maybe_unused]] const __m256i unpack256 = LoadUnpackShuffle256<DataSize, MinBackup>();
        #endif

        auto restoreOne = [&](const size_t idx) noexcept {
            std::memcpy(baseAddr + idx * DataSize, backups + idx * MinBackup, MinBackup);
            recBytes[idx] = ErrorStatus::None;
        };

        for (const DirtySpan& span : spans) {
            size_t i         = span.start;
            const size_t end = i + span.len;

            if (span.len == 1) {
                if (recBytes[i] != ErrorStatus::None) {
                    restoreOne(i);
                }
                continue;
            }

            #if defined(__AVX2__)
            if constexpr (kPacked16 == 8 || kPacked16 == 4) {
                for (; i + kElems32 <= end; i += kElems32) {
                    const uint32_t zmask = RecordZeroMask<kElems32>(recBytes + i);
                    if (__builtin_expect(zmask == 0, 1)) {
                        __m256i unpacked;
                        if constexpr (DataSize == 2 && MinBackup == 1) {
                            const __m128i b16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(backups + i));
                            unpacked = _mm256_cvtepu8_epi16(b16);
                        } else if constexpr (kPacked16 == 8) {
                            const __m128i b16  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(backups + i * MinBackup));
                            const __m256i b256 = _mm256_permute4x64_epi64(_mm256_castsi128_si256(b16), 0x50);
                            unpacked = _mm256_shuffle_epi8(b256, unpack256);
                        } else {
                            const __m128i b8   = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(backups + i * MinBackup));
                            const __m256i b256 = _mm256_inserti128_si256(_mm256_castsi128_si256(b8), _mm_srli_si128(b8, 4), 1);
                            unpacked = _mm256_shuffle_epi8(b256, unpack256);
                        }
                        const __m256i cur  = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(baseAddr + i * DataSize));
                        const __m256i rest = _mm256_or_si256(_mm256_and_si256(cur, keep256), unpacked);
                        _mm256_storeu_si256(reinterpret_cast<__m256i*>(baseAddr + i * DataSize), rest);
                        FillRecordBytes<kElems32>(recBytes + i, ErrorStatus::None);
                    } else if (zmask != kAllZero32) {
                        uint32_t nz = zmask ^ kAllZero32;
                        while (nz != 0) {
                            restoreOne(i + static_cast<unsigned>(__builtin_ctz(nz)));
                            nz &= (nz - 1);
                        }
                    }
                }
            }
            #endif

            #if defined(__SSSE3__) || defined(__SSE2__)
            for (; i + kElems16 <= end; i += kElems16) {
                if constexpr (DataSize == 2 && MinBackup == 1) {
                    const uint32_t zmask = RecordZeroMask<8>(recBytes + i);
                    if (__builtin_expect(zmask == 0, 1)) {
                        const __m128i b8   = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(backups + i));
                        const __m128i cur  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(baseAddr + i * 2));
                        const __m128i rest = _mm_or_si128(_mm_and_si128(cur, keep128), _mm_unpacklo_epi8(b8, zero128));
                        _mm_storeu_si128(reinterpret_cast<__m128i*>(baseAddr + i * 2), rest);
                        FillRecordBytes<8>(recBytes + i, ErrorStatus::None);
                    } else if (zmask != 0xFFu) {
                        uint32_t nz = zmask ^ 0xFFu;
                        while (nz != 0) {
                            restoreOne(i + static_cast<unsigned>(__builtin_ctz(nz)));
                            nz &= (nz - 1);
                        }
                    }
                }
                #if defined(__SSSE3__)
                else {
                    const uint32_t zmask = RecordZeroMask<kElems16>(recBytes + i);
                    if (__builtin_expect(zmask == 0, 1)) {
                        const __m128i b    = LoadLowBytes128<kPacked16>(backups + i * MinBackup);
                        const __m128i cur  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(baseAddr + i * DataSize));
                        const __m128i rest = _mm_or_si128(_mm_and_si128(cur, keep128), _mm_shuffle_epi8(b, unpack128));
                        _mm_storeu_si128(reinterpret_cast<__m128i*>(baseAddr + i * DataSize), rest);
                        FillRecordBytes<kElems16>(recBytes + i, ErrorStatus::None);
                    } else if (zmask != kAllZero16) {
                        uint32_t nz = zmask ^ kAllZero16;
                        while (nz != 0) {
                            restoreOne(i + static_cast<unsigned>(__builtin_ctz(nz)));
                            nz &= (nz - 1);
                        }
                    }
                }
                #else
                else {
                    break;
                }
                #endif
            }
            #endif

            for (; i < end; ++i) {
                if (recBytes[i] != ErrorStatus::None) {
                    restoreOne(i);
                }
            }
        }
    }

    void RestoreSpansGeneric(
        const std::vector<DirtySpan>& spans,
        uint8_t* const baseAddr,
        const uint8_t* const __restrict__ backups,
        uint8_t* const __restrict__ recBytes,
        const size_t dataSize,
        const size_t minBackup) noexcept
    {
        for (const DirtySpan& span : spans) {
            const size_t end = static_cast<size_t>(span.start) + span.len;
            for (size_t i = span.start; i < end; ++i) {
                if (recBytes[i] != ErrorStatus::None) {
                    HalfOpenRange::CopySmall(backups + i * minBackup, minBackup, baseAddr + i * dataSize);
                    recBytes[i] = ErrorStatus::None;
                }
            }
        }
    }

    } // namespace

    // -----------------------------------------------------------------------------
    // Kernel Selectors (called once in ApproximateBufferArrayRecord's constructor)
    // -----------------------------------------------------------------------------

    BackupMaskKernelFn SelectBackupMaskKernel(const size_t dataSize, const size_t minBackup) noexcept {
    #if LSB_DROPPING
        if (dataSize > 8 || minBackup == 0 || minBackup > dataSize) {
            return &BackupAndMaskGeneric;
        }
        switch ((dataSize << 4) | minBackup) {
            case (1u << 4) | 1u: return &BackupAndMaskContiguous<1>;
            case (2u << 4) | 2u: return &BackupAndMaskContiguous<2>;
            case (4u << 4) | 4u: return &BackupAndMaskContiguous<4>;
            case (8u << 4) | 8u: return &BackupAndMaskContiguous<8>;

            case (2u << 4) | 1u: return &BackupAndMaskStrided<2, 1>;

            case (4u << 4) | 1u: return &BackupAndMaskStrided<4, 1>;
            case (4u << 4) | 2u: return &BackupAndMaskStrided<4, 2>;
            case (4u << 4) | 3u: return &BackupAndMaskStrided<4, 3>;

            case (8u << 4) | 1u: return &BackupAndMaskStrided<8, 1>;
            case (8u << 4) | 2u: return &BackupAndMaskStrided<8, 2>;
            case (8u << 4) | 3u: return &BackupAndMaskStrided<8, 3>;
            case (8u << 4) | 4u: return &BackupAndMaskStrided<8, 4>;
            case (8u << 4) | 5u: return &BackupAndMaskStrided<8, 5>;
            case (8u << 4) | 6u: return &BackupAndMaskStrided<8, 6>;
            case (8u << 4) | 7u: return &BackupAndMaskStrided<8, 7>;

            default:             return &BackupAndMaskGeneric;
        }
    #else
        (void)dataSize;
        (void)minBackup;
        return nullptr;
    #endif
    }

    RestoreSpansKernelFn SelectRestoreSpansKernel(const size_t dataSize, const size_t minBackup) noexcept {
        if (dataSize > 8 || minBackup == 0 || minBackup > dataSize) {
            return &RestoreSpansGeneric;
        }
        switch ((dataSize << 4) | minBackup) {
            case (1u << 4) | 1u: return &RestoreSpansContiguous<1>;
            case (2u << 4) | 2u: return &RestoreSpansContiguous<2>;
            case (4u << 4) | 4u: return &RestoreSpansContiguous<4>;
            case (8u << 4) | 8u: return &RestoreSpansContiguous<8>;

            case (2u << 4) | 1u: return &RestoreSpansStrided<2, 1>;

            case (4u << 4) | 1u: return &RestoreSpansStrided<4, 1>;
            case (4u << 4) | 2u: return &RestoreSpansStrided<4, 2>;
            case (4u << 4) | 3u: return &RestoreSpansStrided<4, 3>;

            case (8u << 4) | 1u: return &RestoreSpansStrided<8, 1>;
            case (8u << 4) | 2u: return &RestoreSpansStrided<8, 2>;
            case (8u << 4) | 3u: return &RestoreSpansStrided<8, 3>;
            case (8u << 4) | 4u: return &RestoreSpansStrided<8, 4>;
            case (8u << 4) | 5u: return &RestoreSpansStrided<8, 5>;
            case (8u << 4) | 6u: return &RestoreSpansStrided<8, 6>;
            case (8u << 4) | 7u: return &RestoreSpansStrided<8, 7>;

            default:             return &RestoreSpansGeneric;
        }
}

} // namespace SimdBufferKernels