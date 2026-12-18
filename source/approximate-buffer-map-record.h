#ifndef APPROXIMATE_BUFFER_MAP_RECORD_H
#define APPROXIMATE_BUFFER_MAP_RECORD_H

/* ==================================================================== */
/* Short Term Approximate Buffer										*/
/* ==================================================================== */

#include "approximate-buffer.h"

#if LSB_DROPPING
typedef std::map<const ADDRINT, std::pair<bool, std::unique_ptr<uint8_t[]>>> RemainingReads; // bool is LSB_DROPPING
#else
typedef std::map<const ADDRINT, uint8_t*> RemainingReads;
#endif

#if MULTIPLE_BER_CONFIGURATION
	#if LOG_FAULTS
		#if !DISTANCE_BASED_FAULT_INJECTOR
			#if MULTIPLE_BER_ELEMENT
				typedef std::map<const ADDRINT, std::pair<double const *, uint64_t*>>				PendingWrites;
			#else
				typedef std::map<const ADDRINT, std::pair<double, uint64_t*>>						PendingWrites;
			#endif
		#else
			typedef std::map<const ADDRINT, std::pair<DistanceBasedInjectorRecord*, uint64_t*>>	PendingWrites;
		#endif
	#else
		#if !DISTANCE_BASED_FAULT_INJECTOR
			#if MULTIPLE_BER_ELEMENT
				typedef std::map<const ADDRINT, double const *>									PendingWrites;
			#else
				typedef std::map<const ADDRINT, double>											PendingWrites;
			#endif
		#else
			typedef std::map<const ADDRINT, DistanceBasedInjectorRecord*>							PendingWrites;
		#endif
	#endif
#else
	#if LOG_FAULTS
		typedef std::map<const ADDRINT, uint64_t*>													PendingWrites;
	#else
		typedef std::set<const ADDRINT>															PendingWrites;
	#endif
#endif

class ApproximateBufferMapRecord : public ApproximateBuffer {
	protected: 
		PendingWrites m_pendingWrites;
		RemainingReads m_remainingReads;
	
		// not proud of this
		#define RemainingReadsIterator IF_LSBDROPPED_ELSE(RemainingReads::iterator, RemainingReads::const_iterator)

		RemainingReadsIterator m_readHint;

		PendingWrites::const_iterator ApplyFaultyWrite(const PendingWrites::const_iterator it);
		void ApplyFaultyWrite(const ADDRINT accessedAddress);
		void ApplyFaultyWrite(const ADDRINT initialAddress, const ADDRINT finalAddress);
		void ApplyAllWriteErrors();
		void RecordFaultyWrite(const ADDRINT address, PendingWrites::const_iterator& hint);

		RemainingReadsIterator ReverseFaultyRead(const RemainingReadsIterator it 									IF_COMMA_LSBDROPPED(const bool reverseLSBDrop = true));
		RemainingReadsIterator ReverseFaultyRead(const ADDRINT accessedAddess 									IF_COMMA_LSBDROPPED(const bool reverseLSBDrop = true));
		RemainingReadsIterator ReverseFaultyRead(const ADDRINT initialAddress, const ADDRINT finalAddress IF_COMMA_LSBDROPPED(const bool reverseLSBDrop = true));
		void ReverseAllReadErrors();

		RemainingReads::const_iterator InvalidateRemainingRead(const RemainingReads::const_iterator it);
		void InvalidateRemainingRead(const ADDRINT accessedAddress);
		void InvalidateRemainingRead(const ADDRINT initialAddress, const ADDRINT finalAddress);

		static ADDRINT GetWriteAddressFromIterator(const PendingWrites::const_iterator& it);
		auto GetWriteBerFromIterator(const PendingWrites::const_iterator& it);

		#if LOG_FAULTS
			static uint64_t* GetWriteErrorsLogFromIterator(const PendingWrites::const_iterator& it);
		#endif

		#if LSB_DROPPING
			bool IsBackedUp(const ADDRINT targetAddress);
		#endif

		void HandleMemoryReadSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread));
		void HandleMemoryWriteSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread));
	public:
		ApproximateBufferMapRecord(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes,
									const InjectionConfigurationReference& injectorCfg);
		~ApproximateBufferMapRecord();

		void BackupReadData(uint8_t* const data IF_COMMA_LSBDROPPED(const bool isLSBDrop = false)) override;

		void ReactivateBuffer(const int64_t creationPeriod) override;
		bool RetireBuffer(const bool giveAwayRecords) override;
		void HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
		void HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) override;
};

#endif /* APPROXIMATE_BUFFER_MAP_RECORD_H */