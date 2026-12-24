#ifndef APPROXIMATE_BUFFER_ARRAY_RECORD_H
#define APPROXIMATE_BUFFER_ARRAY_RECORD_H

/* ==================================================================== */
/* Long Term Approximate Buffer											*/
/* ==================================================================== */

#include "approximate-buffer.h"

#include <array>
#include <memory>
#include <vector>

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

#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
	class WriteSupportRecord {
		public:
			#if MULTIPLE_BER_CONFIGURATION
				#if !DISTANCE_BASED_FAULT_INJECTOR
					#if MULTIPLE_BER_ELEMENT
						double const * writeSupport;
					#else
						double writeSupport;
					#endif
				#else
					DistanceBasedInjectorRecord* writeSupport;
				#endif
			#endif

			#if LOG_FAULTS
				uint64_t* writeErrorsCountByBit;
			#endif
	};
#endif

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

			inline std::unique_ptr<T[]> Acquire(size_t needed, size_t& outCap) {
				const size_t bucket = BucketFor(needed, outCap);
				auto& stack = m_buckets[bucket];
				if (__builtin_expect(!stack.empty(), 1)) {
					std::unique_ptr<T[]> ptr = std::move(stack.back());
					stack.pop_back();
					return ptr;
				}
				if constexpr (ZeroInit) {
					return std::make_unique<T[]>(outCap);
				} else {
					return std::unique_ptr<T[]>(new T[outCap]);
				}
			}

			inline void Release(std::unique_ptr<T[]> ptr, size_t cap) {
				if (!ptr) { return; }
				size_t roundedCap = 0;
				const size_t bucket = BucketFor(cap, roundedCap);
				m_buckets[bucket].push_back(std::move(ptr));
			}

		private:
			std::array<std::vector<std::unique_ptr<T[]>>, kNumBuckets> m_buckets;
    };

    using InjectionRecordPool = SlabPool<InjectionRecord, true>;
    using ReadBackupsPool     = SlabPool<uint8_t, false>;

    extern InjectionRecordPool g_injectionRecords;
    extern ReadBackupsPool g_readBackups;

    #if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
        using WriteSupportRecordPool = SlabPool<WriteSupportRecord, false>;
        extern WriteSupportRecordPool g_writeSupportRecordPool;
    #endif

    #if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
        using LastAccessPeriodPool = SlabPool<int64_t, false>;
        extern LastAccessPeriodPool g_lastAccessPeriodPool;
    #endif
}

class ApproximateBufferArrayRecord : public ApproximateBuffer {
	protected: 
		std::unique_ptr<InjectionRecord[]> m_records;
        std::unique_ptr<uint8_t[]> m_readBackups;
        size_t m_recordsCapacity     = 0;
        size_t m_readBackupsCapacity = 0;

		#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
            std::unique_ptr<WriteSupportRecord[]> m_writeSupportRecords;
            size_t m_writeSupportRecordsCapacity = 0;
        #endif

		static constexpr size_t kMaxDirtyIndices = 1024;
        std::vector<uint32_t> m_dirtyIndices;
        bool m_dirtyListOverflow = false;
        bool m_hasDirtyWrites    = false;

		size_t m_highestInjectedElement;
		size_t m_lowestInjectedElement;

		uint8_t* GetBackupAddressFromIndex(const size_t index) const;

		void InitializeRecordsAndBackups(const int64_t period) override;
		void GiveAwayRecordsAndBackups(const bool giveAway) override;


		void ApplyWriteFault(const size_t elementIndex, const ADDRINT accessedAddress);
		void ReverseFaultyRead(const size_t elementIndex, const ADDRINT accessedAddress);

		void RecordFaultyWriteSupport(const size_t elementIndex);

		auto GetWriteBer(const size_t elementIndex);

		void ProcessWrittenMemoryElement(InjectionRecord* const records, const size_t elementIndex, const uint8_t newStatus, const bool shouldInject);
		uint8_t ProcessReadMemoryElement(InjectionRecord* const records, const size_t elementIndex, const ADDRINT accessedAddress IF_COMMA_LSBDROPPED(const bool reverseLSBDrop = true));

		#if !DISTANCE_BASED_FAULT_INJECTOR
			void InjectReadMemoryElement(const ADDRINT accessedAddress, const ErrorType readBer
				#if LSB_DROPPING
					, const uint8_t currentErrorStatus
					, const bool hasLSBDropping
				#endif
				IF_COMMA_LOGGING_FAULTS(ErrorCountsByBitType errorCountsByBit));
		#endif

		void HandleMemoryReadSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread));
		void HandleMemoryWriteSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread));

	public:
		ApproximateBufferArrayRecord(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes,
								const InjectionConfigurationReference& injectorCfg);

		ApproximateBufferArrayRecord(const ApproximateBufferArrayRecord&) = delete;
		ApproximateBufferArrayRecord(const ApproximateBufferArrayRecord&&) = delete;

		~ApproximateBufferArrayRecord();
		
		void BackupReadData(uint8_t* const data IF_COMMA_LSBDROPPED(const bool isLSBDrop = false)) override;

		void ReactivateBuffer(const int64_t creationPeriod) override;
		bool RetireBuffer(const bool giveAwayRecords) override;
		void HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;

		#if ENABLE_FAST_READ_SKIP
			#if ENABLE_FAST_READ_SKIP
			inline void CommitFastReadSkip(const uint64_t consumedBytes, const uint64_t consumedElems, const bool isThreadInjectionEnabled) {
				const bool shouldInject = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled); // TODO: check if really necessary, but i think it is

				this->m_periodLog.IncreaseAccess(shouldInject, AccessTypes::Read, static_cast<uint32_t>(consumedBytes));

				if (shouldInject) {
					this->m_faultInjector.ConsumeFastReadSkip(consumedElems);
				}
			}
			#endif
		#endif
	};

#endif /* APPROXIMATE_BUFFER_ARRAY_RECORD_H */