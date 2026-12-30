#ifndef RANGE_H
#define RANGE_H

#include <cstdint>
#include <string>
#include <pin.H>
#include <iostream>
#include "compiling-options.h"

// tried to split into .h and .cpp but lost 14% performance due to poor inlining


class HalfOpenRange {
protected:
    const ADDRINT m_initialAddress;
    const ADDRINT m_finalAddress; // Exclusive: [m_initialAddress, m_finalAddress)

public:
    // Invariant: non-empty (initialAddress < finalAddress) so operator< stays irreflexive.
    constexpr HalfOpenRange(const ADDRINT initialAddress, const ADDRINT finalAddress) noexcept
        : m_initialAddress(initialAddress), m_finalAddress(finalAddress) {
        assert(m_initialAddress < m_finalAddress);
    }

    static constexpr HalfOpenRange FromBaseAndSize(const ADDRINT base, const size_t byteSize) noexcept {
        assert(byteSize > 0);
        assert(base <= std::numeric_limits<ADDRINT>::max() - byteSize);
        return HalfOpenRange(base, base + byteSize);
    }

    constexpr ADDRINT initial() const noexcept { return m_initialAddress; }
    constexpr ADDRINT final()   const noexcept { return m_finalAddress; }

    constexpr size_t size() const noexcept {
        return static_cast<size_t>(m_finalAddress - m_initialAddress);
    }

    constexpr std::ptrdiff_t ssize() const noexcept {
        return static_cast<std::ptrdiff_t>(m_finalAddress - m_initialAddress);
    }

    constexpr bool IsEqual(const HalfOpenRange& other) const noexcept {
        return m_initialAddress == other.m_initialAddress &&
               m_finalAddress == other.m_finalAddress;
    }

    // Single-branch unsigned range check (exact for all ADDRINT when initial < final).
    constexpr bool DoesIntersectWith(const ADDRINT address) const noexcept {
        return (address - m_initialAddress) < (m_finalAddress - m_initialAddress);
    }

    constexpr bool DoesIntersectWith(const HalfOpenRange& other) const noexcept {
        return m_initialAddress < other.m_finalAddress &&
               m_finalAddress > other.m_initialAddress;
    }

    // Disjoint-range ordering: equivalent iff ranges intersect.
    friend constexpr bool operator<(const HalfOpenRange& lhv, const HalfOpenRange& rhv) noexcept {
        return lhv.m_finalAddress <= rhv.m_initialAddress;
    }

    // Transparent comparator: lets std::set / std::map find() take a raw ADDRINT directly.
    struct LookupLess {
        using is_transparent = void;

        constexpr bool operator()(const HalfOpenRange& lhv, const HalfOpenRange& rhv) const noexcept {
            return lhv.m_finalAddress <= rhv.m_initialAddress;
        }
        constexpr bool operator()(const HalfOpenRange& r, const ADDRINT addr) const noexcept {
            return r.m_finalAddress <= addr;
        }
        constexpr bool operator()(const ADDRINT addr, const HalfOpenRange& r) const noexcept {
            return addr < r.m_initialAddress;
        }
    };

	[[gnu::always_inline]] static inline void CopySmall(const uint8_t* const __restrict__ src, const size_t n, uint8_t* const __restrict__ dst) noexcept {
		switch (__builtin_expect(n,1)) {
			case 1:  dst[0] = src[0]; return;
			case 2:  std::memcpy(dst, src, 2); return;
			case 4:  std::memcpy(dst, src, 4); return;
			case 8:  std::memcpy(dst, src, 8); return;
			case 0:  return;
			default: std::memcpy(dst, src, n); return;
		}
	}
};

static_assert(std::is_trivially_copyable_v<HalfOpenRange>);

/*class ClosedRange { //for map search, allows empty ranges
private:
    const ADDRINT m_initialAddress;
    const ADDRINT m_finalAddress; // Inclusive: [m_initialAddress, m_finalAddress]

public:
    // Invariant: non-empty (initialAddress <= finalAddress) so operator< stays irreflexive.
    constexpr ClosedRange(const ADDRINT initialAddress, const ADDRINT finalAddress) noexcept
        : m_initialAddress(initialAddress), m_finalAddress(finalAddress) {
        assert(m_initialAddress <= m_finalAddress);
    }

    static constexpr ClosedRange FromBaseAndSize(const ADDRINT base, const size_t byteSize) noexcept {
        assert(byteSize > 0);
        assert(base <= std::numeric_limits<ADDRINT>::max() - (byteSize - 1));
        return ClosedRange(base, base + (byteSize - 1));
    }

    constexpr ADDRINT initial() const noexcept { return m_initialAddress; }
    constexpr ADDRINT final()   const noexcept { return m_finalAddress; }

    // Note: wraps to 0 only for the full address space [0, UINTPTR_MAX].
    constexpr size_t size() const noexcept {
        return static_cast<size_t>(m_finalAddress - m_initialAddress) + 1;
    }

    constexpr std::ptrdiff_t ssize() const noexcept {
        return static_cast<std::ptrdiff_t>(size());
    }

    constexpr bool IsEqual(const ClosedRange& other) const noexcept {
        return m_initialAddress == other.m_initialAddress &&
               m_finalAddress == other.m_finalAddress;
    }

    // Single-branch unsigned range check (overflow-free even if m_finalAddress == UINTPTR_MAX).
    constexpr bool DoesIntersectWith(const ADDRINT address) const noexcept {
        return (address - m_initialAddress) <= (m_finalAddress - m_initialAddress);
    }

    constexpr bool DoesIntersectWith(const ClosedRange& other) const noexcept {
        return m_initialAddress <= other.m_finalAddress &&
               m_finalAddress >= other.m_initialAddress;
    }

    // Disjoint-range ordering: equivalent iff ranges intersect.
    friend constexpr bool operator<(const ClosedRange& lhv, const ClosedRange& rhv) noexcept {
        return lhv.m_finalAddress < rhv.m_initialAddress;
    }

    // Transparent comparator: lets std::set / std::map find() take a raw ADDRINT directly.
    struct LookupLess {
        using is_transparent = void;

        constexpr bool operator()(const ClosedRange& lhv, const ClosedRange& rhv) const noexcept {
            return lhv.m_finalAddress < rhv.m_initialAddress;
        }
        constexpr bool operator()(const ClosedRange& r, const ADDRINT addr) const noexcept {
            return r.m_finalAddress < addr;
        }
        constexpr bool operator()(const ADDRINT addr, const ClosedRange& r) const noexcept {
            return addr < r.m_initialAddress;
        }
    };
};

static_assert(std::is_trivially_copyable_v<ClosedRange>);*/

class SizedRange : public HalfOpenRange {
protected:
    const size_t m_dataSizeInBytes;
    const bool m_isPowerOfTwoSize;
    const uint8_t m_dataSizeShift; 

public:
    SizedRange(const ADDRINT start_address, const ADDRINT end_address, const size_t dataSizeInBytes)
        : HalfOpenRange(start_address, end_address),
          m_dataSizeInBytes(dataSizeInBytes),
          m_isPowerOfTwoSize(isPowerOfTwo(dataSizeInBytes)),
          m_dataSizeShift(powerOfTwoShift(dataSizeInBytes)) {
        if (dataSizeInBytes == 0) {
            std::cerr << "ApproxSS Error: dataSizeInBytes must be greater than 0" << std::endl;
            PIN_ExitProcess(EXIT_FAILURE);
        }
    }

    static constexpr bool isPowerOfTwo(const size_t n) noexcept {
        return n != 0 && (n & (n - 1)) == 0;
    }

    static constexpr uint8_t powerOfTwoShift(const size_t n) noexcept {
        return isPowerOfTwo(n) ? static_cast<uint8_t>(__builtin_ctzll(n)) : 0;
    }

    size_t GetSoftwareBufferSizeInBytes() const noexcept {
        return this->size();
    }

    std::ptrdiff_t GetSoftwareBufferSSizeInBytes() const noexcept {
        return this->ssize();
    }

    size_t GetNumberOfElements() const noexcept {
        const size_t totalBytes = this->GetSoftwareBufferSizeInBytes();
        if (__builtin_expect(this->m_isPowerOfTwoSize, 1)) {
            return totalBytes >> this->m_dataSizeShift;
        }
        return totalBytes / this->m_dataSizeInBytes;
    }

	static size_t GetIndexFromAddress(const ADDRINT address, const ADDRINT initialAddress, const bool isPower, const uint8_t dataShift, const size_t dataSize) noexcept {
        const ADDRINT byteOffset = address - initialAddress;
        if (__builtin_expect(isPower, 1)) {
            return static_cast<size_t>(byteOffset >> dataShift);
        }
        return static_cast<size_t>(byteOffset / dataSize);
    }

    size_t GetIndexFromAddress(const ADDRINT address) const noexcept {
        return SizedRange::GetIndexFromAddress(
				address,
				this->m_initialAddress,
				this->m_isPowerOfTwoSize,
				this->m_dataSizeShift,
				this->m_dataSizeInBytes);
    }

    ADDRINT GetAddressFromIndex(const size_t elementIndex) const noexcept {
        return this->initial() + (elementIndex * this->m_dataSizeInBytes);
    }

    size_t GetAlignmentOffset(const ADDRINT address) const noexcept {
        const ADDRINT byteOffset = address - this->initial();
        if (__builtin_expect(this->m_isPowerOfTwoSize, 1)) {
            return static_cast<size_t>(byteOffset & (this->m_dataSizeInBytes - 1));
        }
        return static_cast<size_t>(byteOffset % this->m_dataSizeInBytes);
    }

    bool IsMisaligned(const ADDRINT address) const noexcept {
        return this->GetAlignmentOffset(address) != 0;
    }

    bool IsIgnorableMisaligned(const ADDRINT address, const uint32_t accessSize) const noexcept {
        return accessSize < this->m_dataSizeInBytes && this->IsMisaligned(address);
    }

	struct IndexingParams {
		ADDRINT initialAddress;
		size_t dataSizeInBytes;
		uint8_t dataSizeShift;
		bool isPowerOfTwoSize;

		[[nodiscard]] size_t GetIndex(const ADDRINT address) const noexcept {
			return SizedRange::GetIndexFromAddress(
				address,
				this->initialAddress,
				this->isPowerOfTwoSize,
				this->dataSizeShift,
				this->dataSizeInBytes);
		}
	};

	[[nodiscard]] IndexingParams GetIndexingParams() const noexcept {
		return IndexingParams{
			this->initial(),
			this->m_dataSizeInBytes,
			this->m_dataSizeShift,
			this->m_isPowerOfTwoSize,
		};
	}
};

#if VECTOR_LOOKUP || ENABLE_PASSIVE_INJECTION
	class EntryRange {
		ADDRINT m_start;
		ADDRINT m_span;

		public:
			EntryRange(const ADDRINT start, const ADDRINT end)
				: m_start(start), m_span(end - start) {} //half-open range [initial, end)

			inline bool Contains(const ADDRINT ea) const {
				return (ea - m_start) < m_span;
			}

			inline ADDRINT Start() const { return m_start; }
			inline ADDRINT Span()  const { return m_span; }
			inline ADDRINT End()   const { return m_start + m_span; }

			inline bool Overlaps(const EntryRange& other) const {
				return m_start < other.End() && other.m_start < End();
			}

			inline bool IsEqual(const EntryRange& other) const {
				return m_start == other.m_start && m_span == other.m_span;
			}
	};
#endif

#endif /* RANGE_H */