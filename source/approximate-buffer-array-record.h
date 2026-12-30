#ifndef APPROXIMATE_BUFFER_ARRAY_RECORD_H
#define APPROXIMATE_BUFFER_ARRAY_RECORD_H

/* ==================================================================== */
/* Long Term Approximate Buffer											*/
/* ==================================================================== */

#include "approximate-buffer.h"

#include <array>
#include <memory>
#include <vector>
#include "simd-buffer-kernels.h"

#if defined(__AVX2__)
    #include <immintrin.h>
#elif defined(__SSE2__)
    #include <emmintrin.h>
#endif

struct ErrorStatus {
	static constexpr uint8_t None = 	0;
	static constexpr uint8_t Read = 	1 << 0;
	static constexpr uint8_t Write =	1 << 1;
	static constexpr uint8_t LSBDrop = 	1 << 2;
};

class InjectionRecord {
	public: 
		uint8_t errorStatus;

	InjectionRecord() {
		this->errorStatus = ErrorStatus::None;
	}
};

namespace BorrowedMemory {
    template <typename T, bool ZeroInit>
    class SlabPool {
		public:
			static constexpr size_t kMinLog2    = 6;  // kMinCap = 64
			static constexpr size_t kMinCap     = size_t(1) << kMinLog2;
			static constexpr size_t kSubBits    = 2;  // 4 sub-classes per power of two (< 25% waste)
			static constexpr size_t kSubMask    = (size_t(1) << kSubBits) - 1;
			static constexpr size_t kMaxMsb     = 62; // Supports up to 2^63 elements without shift overflow
			static constexpr size_t kNumBuckets = 1 + (kMaxMsb - kMinLog2 + 1) * (size_t(1) << kSubBits); // 229

			static inline size_t BucketFor(size_t n, size_t& outCap) {
				if (n <= kMinCap) {
					outCap = kMinCap;
					return 0;
				}
				const size_t v       = n - 1;
				const unsigned msb   = 63u - static_cast<unsigned>(__builtin_clzll(v));
				const unsigned shift = msb - static_cast<unsigned>(kSubBits);
				const size_t top     = v >> shift; // 4..7 (implicit leading 1 + 2 mantissa bits)
				const size_t sub     = top & kSubMask;

				outCap = (top + 1) << shift;
				return 1 + (msb - kMinLog2) * (size_t(1) << kSubBits) + sub;
			}

			inline std::unique_ptr<T[]> AcquireFromBucket(const size_t bucket, const size_t cap) {
				auto& stack = m_buckets[bucket];
				if (__builtin_expect(!stack.empty(), 1)) {
					std::unique_ptr<T[]> ptr = std::move(stack.back());
					stack.pop_back();
					return ptr;
				}
				if constexpr (ZeroInit) {
					return std::make_unique<T[]>(cap);
				} else {
					return std::unique_ptr<T[]>(new T[cap]);
				}
			}

			inline void ReleaseToBucket(std::unique_ptr<T[]> ptr, const size_t bucket) {
				if (!ptr) { return; }
				m_buckets[bucket].push_back(std::move(ptr));
			}

			inline std::unique_ptr<T[]> Acquire(size_t needed, size_t& outCap) {
				const size_t bucket = BucketFor(needed, outCap);
				return AcquireFromBucket(bucket, outCap);
			}

			inline void Release(std::unique_ptr<T[]> ptr, size_t cap) {
				if (!ptr) { return; }
				size_t roundedCap = 0;
				const size_t bucket = BucketFor(cap, roundedCap);
				ReleaseToBucket(std::move(ptr), bucket);
			}

		private:
			std::array<std::vector<std::unique_ptr<T[]>>, kNumBuckets> m_buckets;
    };

    using InjectionRecordPool = SlabPool<InjectionRecord, true>;
    using ReadBackupsPool     = SlabPool<uint8_t, false>;

    extern InjectionRecordPool g_injectionRecords;
    extern ReadBackupsPool g_readBackups;
}

class ApproximateBufferArrayRecord final : public ApproximateBuffer {
	protected: 
		std::unique_ptr<InjectionRecord[]> m_records;
		std::unique_ptr<uint8_t[]>         m_readBackups;
		const size_t m_numElements;
		size_t m_recordsBucket     = 0;
		size_t m_recordsRoundedCap = 0;
		size_t m_readBackupsBucket     = 0;
		size_t m_readBackupsRoundedCap = 0;

		// Bounded O(1) LRU retention cache for retired buffers' clean slabs.
		// Protected by g_pinLock when PIN_LOCKED is enabled.
		static constexpr size_t kMaxRetainedBuffers = 32;
		static inline ApproximateBufferArrayRecord* s_retainedHead  = nullptr;
		static inline ApproximateBufferArrayRecord* s_retainedTail  = nullptr;
		static inline size_t                        s_retainedCount = 0;

		ApproximateBufferArrayRecord* m_retainedPrev     = nullptr;
		ApproximateBufferArrayRecord* m_retainedNext     = nullptr;
		bool                          m_inRetentionCache = false;

		inline void AcquireSlabsFromPool() {
			this->m_records     = BorrowedMemory::g_injectionRecords.AcquireFromBucket(this->m_recordsBucket, this->m_recordsRoundedCap);
			this->m_readBackups = BorrowedMemory::g_readBackups.AcquireFromBucket(this->m_readBackupsBucket, this->m_readBackupsRoundedCap);
		}

		inline void ReleaseSlabsToPool() {
			BorrowedMemory::g_injectionRecords.ReleaseToBucket(std::move(this->m_records), this->m_recordsBucket);
			BorrowedMemory::g_readBackups.ReleaseToBucket(std::move(this->m_readBackups), this->m_readBackupsBucket);
		}

		inline void UnlinkFromRetentionCache() noexcept {
			ApproximateBufferArrayRecord* const prev = this->m_retainedPrev;
			ApproximateBufferArrayRecord* const next = this->m_retainedNext;
			if (prev != nullptr) {
				prev->m_retainedNext = next;
			} else {
				s_retainedHead = next;
			}
			if (next != nullptr) {
				next->m_retainedPrev = prev;
			} else {
				s_retainedTail = prev;
			}
			this->m_retainedPrev     = nullptr;
			this->m_retainedNext     = nullptr;
			this->m_inRetentionCache = false;
			--s_retainedCount;
		}

		inline void PushToRetentionCache() {
			this->m_retainedPrev = nullptr;
			this->m_retainedNext = s_retainedHead;
			if (s_retainedHead != nullptr) {
				s_retainedHead->m_retainedPrev = this;
			} else {
				s_retainedTail = this;
			}
			s_retainedHead           = this;
			this->m_inRetentionCache = true;
			if (__builtin_expect(++s_retainedCount > kMaxRetainedBuffers, 0)) {
				ApproximateBufferArrayRecord* const victim = s_retainedTail;
				victim->UnlinkFromRetentionCache();
				victim->ReleaseSlabsToPool();
			}
		}

		using DirtySpan = SimdBufferKernels::DirtySpan;

		static constexpr size_t kMaxDirtySpans = 1024;
		std::vector<DirtySpan> m_dirtySpans;
		std::vector<DirtySpan> m_dirtyWriteSpans;
		bool m_dirtyListOverflow      = false;
		bool m_dirtyWriteListOverflow = false;
		bool m_hasDirtyWrites         = false;

		#if LSB_DROPPING
			SimdBufferKernels::BackupMaskKernelFn m_backupMaskKernel = nullptr;
		#endif
		SimdBufferKernels::RestoreSpansKernelFn m_restoreSpansKernel = nullptr;

		size_t m_highestInjectedElement;
		size_t m_lowestInjectedElement;

		uint8_t* GetBackupAddressFromIndex(const size_t index) const;

		void InitializeRecordsAndBackups(const int64_t period) override;
		void GiveAwayRecordsAndBackups(const bool giveAway) override;


		void ApplyWriteFault(const size_t elementIndex, const ADDRINT accessedAddress);
		void ReverseFaultyRead(const size_t elementIndex, const ADDRINT accessedAddress);

		void ProcessWrittenMemoryElement(InjectionRecord* const records, const size_t elementIndex, const uint8_t newStatus, const bool shouldInject);
		uint8_t ProcessReadMemoryElement(InjectionRecord* const records, const size_t elementIndex, const ADDRINT accessedAddress IF_COMMA_LSBDROPPED(const bool reverseLSBDrop = true));

		void InjectReadMemoryElement(const ADDRINT accessedAddress
			#if LSB_DROPPING
				, const uint8_t currentErrorStatus
				, const bool hasLSBDropping
			#endif
			IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ errorCountsByBit));

		void HandleMemoryReadSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread));
		void HandleMemoryWriteSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread));


		[[gnu::always_inline]] inline void RecordDirtySpan(const size_t start, const size_t len) noexcept {
			if (__builtin_expect(this->m_dirtyListOverflow || len == 0, 0)) {
				return;
			}
			if (__builtin_expect(
					(start + len) > std::numeric_limits<uint32_t>::max(), 0)) {
				this->m_dirtyListOverflow = true;
				return;
			}
			const uint32_t s = static_cast<uint32_t>(start);
			const uint32_t l = static_cast<uint32_t>(len);
			if (!this->m_dirtySpans.empty()) {
				DirtySpan& back = this->m_dirtySpans.back();
				if (back.start + back.len == s) {
					back.len += l;
					return;
				}
			}
			if (__builtin_expect(this->m_dirtySpans.size() < kMaxDirtySpans, 1)) {
				this->m_dirtySpans.push_back(DirtySpan{ s, l });
			} else {
				this->m_dirtyListOverflow = true;
			}
		}

		[[gnu::always_inline]] inline void RecordDirtyWriteSpan(const size_t start, const size_t len) noexcept {
			if (__builtin_expect(this->m_dirtyWriteListOverflow || len == 0, 0)) {
				return;
			}
			if (__builtin_expect(
					(start + len) > std::numeric_limits<uint32_t>::max(), 0)) {
				this->m_dirtyWriteListOverflow = true;
				return;
			}
			const uint32_t s = static_cast<uint32_t>(start);
			const uint32_t l = static_cast<uint32_t>(len);
			if (!this->m_dirtyWriteSpans.empty()) {
				DirtySpan& back = this->m_dirtyWriteSpans.back();
				if (back.start + back.len == s) {
					back.len += l;
					return;
				}
			}
			if (__builtin_expect(this->m_dirtyWriteSpans.size() < kMaxDirtySpans, 1)) {
				this->m_dirtyWriteSpans.push_back(DirtySpan{ s, l });
			} else {
				this->m_dirtyWriteListOverflow = true;
			}
		}

		void FlushPendingWritesInRange(
			size_t rangeStart,
			size_t rangeEnd,
			ADDRINT rangeBaseAddr,
			size_t dataSize);

		void ClearReadFaultsInRange(
			size_t rangeStart,
			size_t rangeEnd,
			ADDRINT rangeBaseAddr,
			size_t dataSize);

		#if LSB_DROPPING
			void MarkReadFaultInjected(uint8_t* const data) override {
				const size_t elementIndex = this->GetIndexFromAddress(reinterpret_cast<ADDRINT>(data));
				this->m_records[elementIndex].errorStatus = ErrorStatus::Read;
			}

			void BackupAndMaskLSBDropRange(
				size_t firstElementIndex,
				size_t numElements,
				uint8_t* __restrict__ data,
				size_t dataSize,
				uint8_t lsbMask) noexcept;

			void PrepareLSBDropOverlapRange(
				size_t firstElementIndex,
				size_t numElements,
				uint8_t* __restrict__ data,
				size_t dataSize,
				uint8_t lsbMask) noexcept;
		#endif

	public:
		ApproximateBufferArrayRecord(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes,
								const InjectionConfigurationReference& injectorCfg);

		ApproximateBufferArrayRecord(const ApproximateBufferArrayRecord&) = delete;
		ApproximateBufferArrayRecord(const ApproximateBufferArrayRecord&&) = delete;

		~ApproximateBufferArrayRecord();
		
		void BackupReadData(uint8_t* const data IF_COMMA_LSBDROPPED(const bool isLSBDrop = false)) override;

		void FlushActiveErrorsToMemory() override;

		void ReactivateBuffer(const int64_t creationPeriod) override;
		bool RetireBuffer(const bool giveAwayRecords) override;
		void HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;

		
		#if ENABLE_FAST_READ_SKIP
			inline void CommitFastReadSkip(const uint64_t consumedBytes, const uint64_t consumedElems) override final {
				this->m_periodLog.IncreaseAccess(true IF_COMMA_PIN_LOCKED(true), AccessTypes::Read, static_cast<size_t>(consumedBytes));
				this->m_faultInjector.ConsumeFastReadSkip(consumedElems);
			}

			void TryArmFastReadSkip(const bool isThreadInjectionEnabled) override final;
    		void TryArmFastReadSkipForRange(const bool isThreadInjectionEnabled, const ADDRINT accessStart, const uint32_t accessSize);
		#endif

		
		#if ENABLE_PASSIVE_INJECTION
			void ApplyPassiveTime(const uint64_t elapsedTime, const bool isPreciseTime, const bool isThreadInjectionEnabled) override final;
		#endif
	};

#endif /* APPROXIMATE_BUFFER_ARRAY_RECORD_H */