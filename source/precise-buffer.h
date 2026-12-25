#ifndef PRECISE_BUFFER_H
#define PRECISE_BUFFER_H

#include "range.h"
#include "period-log.h"
#include "injector-configuration.h"
#include "tracking-buffer.h"
#include "read-then-stats.h"

class PreciseBuffer final : virtual public TrackingBuffer<true> {
	protected:
		const int64_t m_configurationId;
		const size_t m_bitDepth;

	public:
		PreciseBuffer(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes,
					  const InjectionConfigurationReference& injectorCfg);

		PreciseBuffer(const PreciseBuffer&) = delete;
		PreciseBuffer(const PreciseBuffer&&) = delete;

		~PreciseBuffer();
		
		int64_t GetConfigurationId() const override;
        size_t GetBitDepth() const override;

		bool RetireBuffer(const bool giveAwayRecords) override; //return true if it's retired
		void ReactivateBuffer(const int64_t creationPeriod) override;

		const InjectionConfigurationReference& GetInjectionConfigurationReference() const override;

		void HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;	

		//virtual void NextPeriod(const int64_t period);
		//virtual void ReactivateBuffer(const int64_t creationPeriod);
		//virtual bool RetireBuffer(const bool giveAwayRecords);

		#if ENABLE_FAST_READ_SKIP
			inline void CommitFastReadSkip(const uint64_t consumedBytes, const uint64_t /*consumedElems*/) override final {
				this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(true), AccessTypes::Read, static_cast<size_t>(consumedBytes));
			}

			void TryArmFastReadSkip(const bool isThreadInjectionEnabled) override final;
		#endif
};

#endif /* PRECISE_BUFFER_H */