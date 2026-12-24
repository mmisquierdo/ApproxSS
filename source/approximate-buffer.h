#ifndef APPROXIMATE_BUFFER_H
#define APPROXIMATE_BUFFER_H

class FaultInjector;

#include "pin.H"

#include <string>
#include <set>
#include <map>
#include <stdlib.h> 
#include <algorithm>
#include <fstream>
#include <iostream>

#include "compiling-options.h"
#include "period-log.h"
#include "injector-configuration.h"
#include "fault-injector.h"
#include "consumption-profile.h"
//#include "range.h"
#include "tracking-buffer.h"

//extern bool g_isGlobalInjectionEnabled;
//extern int g_level;
extern int64_t g_currentPeriod;

class ApproximateBuffer : public TrackingBuffer<false> {
	protected:
		const size_t m_minimumReadBackupSize;
		//uint64_t m_creationPeriod;
		//PIN_LOCK m_bufferLock;

		#if DISTANCE_BASED_FAULT_INJECTOR
			DistanceBasedFaultInjector m_faultInjector;
		#elif GRANULAR_FAULT_INJECTOR
			GranularFaultInjector m_faultInjector;
		#elif CUSTOM_FAULT_INJECTOR
			CustomInjector m_faultInjector;
		#else
			FaultInjector m_faultInjector;
		#endif

		#if ENABLE_PASSIVE_INJECTION
			#if !DISTANCE_BASED_FAULT_INJECTOR
				std::unique_ptr<int64_t[]> m_lastAccessPeriod;
            	size_t m_lastAccessPeriodCapacity = 0;
				void UpdateLastAccessPeriod(const ADDRINT initialAddress, const uint32_t accessSize);
				void UpdateLastAccessPeriod(const ADDRINT accessedAddress);
				void UpdateLastAccessPeriod(const size_t elementIndex);
			#else
				int64_t m_lastPassiveInjectionPeriod; 
			#endif

			void ApplyPassiveFault(const size_t elementIndex, const ADDRINT accessedAddress);
			void ApplyPassiveFault(const ADDRINT initialAddress, const ADDRINT finalAddress);
			void ApplyPassiveFault(const ADDRINT accessedAddress);
			void ApplyAllPassiveErrors();

			#if LOG_FAULTS
				uint64_t* GetPassiveErrorsLogFromIterator(const BufferLogs<false>::const_iterator& it) const;
				void AdvanceBufferLogIterator(BufferLogs<false>::const_iterator& it) const;
			#endif
		#endif

		virtual void InitializeRecordsAndBackups(const int64_t period);
		virtual void GiveAwayRecordsAndBackups(const bool giveAway);

		int64_t GetCurrentPassiveBerMarker() const;
		bool GetShouldInject(const size_t errorCat, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) const;
		size_t GetTotalNecessaryReadBackupSize() const;

	public:
		ApproximateBuffer(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes,
						  const InjectionConfigurationReference& injectorCfg);

		ApproximateBuffer(const ApproximateBuffer&) = delete;
		ApproximateBuffer(const ApproximateBuffer&&) = delete;

		virtual ~ApproximateBuffer();
		
		int64_t GetConfigurationId() const override;
        size_t GetBitDepth() const override;

		const InjectionConfigurationReference& GetInjectionConfigurationReference() const override;

		virtual void BackupReadData(uint8_t* const data IF_COMMA_LSBDROPPED(const bool isLSBDrop = false)) = 0;

		void NextPeriod(const int64_t period) override;
		void ReactivateBuffer(const int64_t creationPeriod) override;
};

#endif /* APPROXIMATE_BUFFER_H */