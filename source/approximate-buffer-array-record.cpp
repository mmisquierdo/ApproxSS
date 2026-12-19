/* ==================================================================== */
/* Long Term Approximate Buffer											*/
/* ==================================================================== */

#include "approximate-buffer-array-record.h"

namespace BorrowedMemory {
	//#if LONG_TERM_BUFFER
		InjectionRecordPool g_injectionRecords;
		ReadBackupsPool g_readBackups;

		#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
			WriteSupportRecordPool g_writeSupportRecordPool;
		#endif
	//#endif

	#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
		LastAccessPeriodPool g_lastAccessPeriodPool;
	#endif
}

//WAS LOCKED
ApproximateBufferArrayRecord::ApproximateBufferArrayRecord(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes,
						  	const InjectionConfigurationReference& injectorCfg) : 
							ApproximateBuffer(start_address, end_address, id, creationPeriod, dataSizeInBytes, injectorCfg) {	
	this->InitializeRecordsAndBackups(creationPeriod);
}

//WAS LOCKED (INDIRECTLY)
ApproximateBufferArrayRecord::~ApproximateBufferArrayRecord() {
	ApproximateBufferArrayRecord::RetireBuffer(false);
	ApproximateBuffer::~ApproximateBuffer();
}

//MUST LOCK
void ApproximateBufferArrayRecord::InitializeRecordsAndBackups(const int64_t period) {
	this->m_lowestInjectedElement = this->GetIndexFromAddress(this->m_finalAddress); // should generate a valid (non-crashing) element
	this->m_highestInjectedElement = this->GetIndexFromAddress(this->m_initialAddress);

	using namespace BorrowedMemory;

	const InjectionRecordPool::iterator recordIt = g_injectionRecords.find(this->GetNumberOfElements());
	if (recordIt != g_injectionRecords.cend()) {
		this->m_records = std::unique_ptr<InjectionRecord[]>(recordIt->second.release());
		g_injectionRecords.erase(recordIt);
	} else {
		this->m_records = std::make_unique<InjectionRecord[]>(this->GetNumberOfElements());
	}

	const ReadBackupsPool::iterator readIt = g_readBackups.find(this->GetTotalNecessaryReadBackupSize());
	if (readIt != g_readBackups.cend()) {
		this->m_readBackups = std::unique_ptr<uint8_t[]>(readIt->second.release());
		g_readBackups.erase(readIt);
	} else {
		//this->m_readBackups = std::unique_ptr<uint8_t[]>((uint8_t*) std::malloc(this->GetTotalNecessaryReadBackupSize())); //"not supported" by Pin 4.0
		//this->m_readBackups = std::make_unique_for_overwrite<uint8_t[]>(this->GetTotalNecessaryReadBackupSize()); //requires C++20, stuck in C++17 by Pin 4.0

		this->m_readBackups = std::unique_ptr<uint8_t[]>(new uint8_t[this->GetTotalNecessaryReadBackupSize()]);
	}

	#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
		const WriteSupportRecordPool::iterator writeIt = g_writeSupportRecordPool.find(this->GetNumberOfElements());
		if (writeIt != g_writeSupportRecordPool.cend()) {
			this->m_writeSupportRecords = std::unique_ptr<WriteSupportRecord[]>(writeIt->second.release());
			g_writeSupportRecordPool.erase(writeIt);
		} else {
			//this->m_writeSupportRecords = std::unique_ptr<WriteSupportRecord[]>((WriteSupportRecord*) std::malloc(sizeof(WriteSupportRecord) * this->GetNumberOfElements())); // "not supported" in Pin 4.0
			this->m_writeSupportRecords = std::unique_ptr<WriteSupportRecord[]>(new WriteSupportRecord[this->GetNumberOfElements()]);
		}
	#endif
}


//MUST LOCK
void ApproximateBufferArrayRecord::GiveAwayRecordsAndBackups(const bool giveAwayRecords) {
	ApproximateBuffer::GiveAwayRecordsAndBackups(giveAwayRecords);

	if (giveAwayRecords) {
		BorrowedMemory::g_injectionRecords.insert({this->GetNumberOfElements(), std::unique_ptr<InjectionRecord[]>(this->m_records.release())});
		BorrowedMemory::g_readBackups.insert({this->GetTotalNecessaryReadBackupSize(), std::unique_ptr<uint8_t[]>(this->m_readBackups.release())});

		#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
			BorrowedMemory::g_writeSupportRecordPool.insert({this->GetNumberOfElements(), std::unique_ptr<WriteSupportRecord[]>(this->m_writeSupportRecords.release())});
		#endif

		#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
			BorrowedMemory::g_lastAccessPeriodPool.insert({this->GetNumberOfElements(), std::unique_ptr<int64_t[]>(this->m_lastAccessPeriod.release())});
		#endif

	} else {
		this->m_records.reset();
		this->m_readBackups.reset();

		#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
			this->m_writeSupportRecords.reset();
		#endif

		#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
			this->m_lastAccessPeriod.reset();
		#endif
	}
}

//WAS LOCKED
bool ApproximateBufferArrayRecord::RetireBuffer(const bool giveAwayRecords) {
	
	if (this->m_isActive >= 1) { //if there's at least one thread using it...
		this->m_isActive--;

		if (this->m_isActive == 0) { // failsafe against repeated retirements
			const size_t lowest     = this->m_lowestInjectedElement;
			const size_t highestEnd = this->m_highestInjectedElement;

			if (lowest < highestEnd) {
				auto* const records   = this->m_records.get();
				const size_t dataSize = this->m_dataSizeInBytes;

				const ADDRINT baseAddr         = this->initial();

				if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
					size_t i = lowest;

				#if defined(__AVX2__)
					const __m256i zero = _mm256_setzero_si256();
					for (; i + 32 <= highestEnd; i += 32) {
						const __m256i chunk = _mm256_loadu_si256(
							reinterpret_cast<const __m256i*>(&records[i]));
						uint32_t nonZeroMask = ~static_cast<uint32_t>(
							_mm256_movemask_epi8(_mm256_cmpeq_epi8(chunk, zero)));

						while (nonZeroMask != 0) {
							const unsigned offset     = static_cast<unsigned>(__builtin_ctz(nonZeroMask));
							const size_t elementIndex = i + offset;
							this->ProcessReadMemoryElement(
								records, elementIndex, baseAddr + elementIndex * dataSize
								IF_COMMA_LSBDROPPED(true));
							nonZeroMask &= (nonZeroMask - 1);
						}
					}
				#elif defined(__SSE2__)
					const __m128i zero = _mm_setzero_si128();
					for (; i + 16 <= highestEnd; i += 16) {
						const __m128i chunk = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(&records[i]));
						// XOR with 0xFFFF (not ~) so upper 16 bits stay 0
						uint32_t nonZeroMask = static_cast<uint32_t>(
							_mm_movemask_epi8(_mm_cmpeq_epi8(chunk, zero))) ^ 0xFFFFu;

						while (nonZeroMask != 0) {
							const unsigned offset     = static_cast<unsigned>(__builtin_ctz(nonZeroMask));
							const size_t elementIndex = i + offset;
							this->ProcessReadMemoryElement(
								records, elementIndex, baseAddr + elementIndex * dataSize
								IF_COMMA_LSBDROPPED(true));
							nonZeroMask &= (nonZeroMask - 1);
						}
					}
				#else
					// Portable 64-bit word scan (8 records per check, endian-independent)
					for (; i + 8 <= highestEnd; i += 8) {
						uint64_t word;
						std::memcpy(&word, &records[i], sizeof(word));
						if (word == 0) {
							continue;
						}
						for (size_t offset = 0; offset < 8; ++offset) {
							if (records[i + offset].errorStatus != ErrorStatus::None) {
								const size_t elementIndex = i + offset;
								this->ProcessReadMemoryElement(
									records, elementIndex, baseAddr + elementIndex * dataSize
									IF_COMMA_LSBDROPPED(true));
							}
						}
					}
				#endif

					// Scalar tail for the remaining elements
					for (; i < highestEnd; ++i) {
						if (records[i].errorStatus != ErrorStatus::None) {
							this->ProcessReadMemoryElement(
								records, i, baseAddr + i * dataSize
								IF_COMMA_LSBDROPPED(true));
						}
					}
				} else {
					// Fallback when sizeof(InjectionRecord) != 1 (or ErrorStatus::None != 0)
					ADDRINT address = baseAddr + lowest * dataSize;
					for (size_t elementIndex = lowest; elementIndex < highestEnd; ++elementIndex, address += dataSize) {
						if (records[elementIndex].errorStatus != ErrorStatus::None) {
							this->ProcessReadMemoryElement(
								records, elementIndex, address
								IF_COMMA_LSBDROPPED(true));
						}
					}
				}
			}

			#if ENABLE_PASSIVE_INJECTION && DISTANCE_BASED_FAULT_INJECTOR // otherwise, applied by the loop above
				this->ApplyAllPassiveErrors();
			#endif

			this->StoreCurrentPeriodLog();

			this->GiveAwayRecordsAndBackups(giveAwayRecords);
			
			return true;
		} else {
			return false;
		}
	} else {
		return true;
	}

	
}

//WAS LOCKED
void ApproximateBufferArrayRecord::ReactivateBuffer(const int64_t period) {
	if (this->m_isActive == 0) { //failsafe againt repeated reactivations
		ApproximateBuffer::ReactivateBuffer(period);
		ApproximateBufferArrayRecord::InitializeRecordsAndBackups(period);
	}

	this->m_isActive++;	
}

//MUST LOCK
void ApproximateBufferArrayRecord::RecordFaultyWriteSupport(const size_t elementIndex) {
	#if MULTIPLE_BER_CONFIGURATION
		#if !DISTANCE_BASED_FAULT_INJECTOR
			this->m_writeSupportRecords[elementIndex].writeSupport = this->m_faultInjector.GetBer(ErrorCategory::Write);
		#else
			this->m_writeSupportRecords[elementIndex].writeSupport = this->m_faultInjector.GetInjectorRecord(ErrorCategory::Write);
		#endif
	#endif

	#if LOG_FAULTS
		this->m_writeSupportRecords[elementIndex].writeErrorsCountByBit	= this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Write);
	#endif
}

uint8_t* ApproximateBufferArrayRecord::GetBackupAddressFromIndex(const size_t index) const {
	return &(this->m_readBackups[index * this->m_minimumReadBackupSize]);
}

//MUST LOCK, remember to change error status later
void ApproximateBufferArrayRecord::ReverseFaultyRead(const size_t elementIndex, const ADDRINT accessedAddress) {
	// LSBDropped: status chacked beforehand 
	HalfOpenRange::CopySmall(this->GetBackupAddressFromIndex(elementIndex), this->m_minimumReadBackupSize, reinterpret_cast<uint8_t*>(accessedAddress));
}

//MUST LOCK
auto ApproximateBufferArrayRecord::GetWriteBer(const size_t elementIndex) {
	#if !DISTANCE_BASED_FAULT_INJECTOR
		#if MULTIPLE_BER_CONFIGURATION 
			return this->m_writeSupportRecords[elementIndex].writeSupport;
		#else
			return this->m_faultInjector.GetBer(ErrorCategory::Write);
		#endif
	#else
		#if MULTIPLE_BER_CONFIGURATION
			return this->m_writeSupportRecords[elementIndex].writeSupport;
		#else
			return this->m_faultInjector.GetInjectorRecord(ErrorCategory::Write);
		#endif
	#endif
}

//MUST LOCK
void ApproximateBufferArrayRecord::ApplyWriteFault(const size_t elementIndex, const ADDRINT accessedAddress) {
	auto ber = this->GetWriteBer(elementIndex);

	#if OVERCHARGE_BER 
		ber += this->m_faultInjector.GetBer(ErrorCategory::Passive, this->m_lastAccessPeriod[elementIndex], this->GetCurrentPassiveBerMarker());
		this->m_lastAccessPeriod[elementIndex] = this->GetCurrentPassiveBerMarker();

		#if OVERCHARGE_FLIP_BACK
			this->m_faultInjector.InjectFaultOvercharged(reinterpret_cast<uint8_t*>(accessedAddress), ber);
		#else
			this->m_faultInjector.InjectFault(reinterpret_cast<uint8_t*>(accessedAddress), ber, nullptr);
		#endif
	#else
		#if !DISTANCE_BASED_FAULT_INJECTOR
			this->m_faultInjector.InjectFault(reinterpret_cast<uint8_t*>(accessedAddress), ber, nullptr IF_COMMA_LOGGING_FAULTS(this->m_writeSupportRecords[elementIndex].writeErrorsCountByBit));
		#else
			//USING THE DISTANCE_BASED_FAULT_INJECTOR THE ERRORS ARE INSERTED EVERY NEXTPERIOD() OR RETIREBUFFER()
			this->m_faultInjector.InjectFault(reinterpret_cast<uint8_t*>(accessedAddress), *ber, static_cast<ssize_t>(this->m_dataSizeInBytes), nullptr IF_COMMA_LOGGING_FAULTS(this->m_writeSupportRecords[elementIndex].writeErrorsCountByBit));
		#endif
	#endif
}

//MUST LOCK
void ApproximateBufferArrayRecord::BackupReadData(uint8_t* const data IF_COMMA_LSBDROPPED(const bool isLSBDrop/*= false*/)) {
	const size_t elementIndex = this->GetIndexFromAddress(reinterpret_cast<ADDRINT>(data));
	uint8_t* const backupAddress = this->GetBackupAddressFromIndex(elementIndex);
	HalfOpenRange::CopySmall(data, this->m_minimumReadBackupSize, backupAddress);

	this->m_lowestInjectedElement = std::min(this->m_lowestInjectedElement, elementIndex);
	this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex+1);

	#if LSB_DROPPING
		this->m_records[elementIndex].errorStatus = isLSBDrop ? ErrorStatus::LSBDrop : ErrorStatus::Read;
	#else
		this->m_records[elementIndex].errorStatus = ErrorStatus::Read;
	#endif
}

//MUST LOCK, UPDATE LOWEST AND HIGHEST INJECTED ELEMENTS
void ApproximateBufferArrayRecord::ProcessWrittenMemoryElement(InjectionRecord* const records, const size_t elementIndex, const uint8_t newStatus, const bool shouldInject) {
	records[elementIndex].errorStatus = newStatus;

	// DO THIS OUTSIDE THE LOOP
	//this->m_lowestInjectedElement = std::min(this->m_lowestInjectedElement, elementIndex);
	//this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex+1);

	#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
		this->UpdateLastAccessPeriod(elementIndex);
	#endif

	#if MULTIPLE_BER_CONFIGURATION || LOG_FAULTS
		if (shouldInject) {
			this->RecordFaultyWriteSupport(elementIndex);
		}
	#endif
}

//MUST LOCK
uint8_t ApproximateBufferArrayRecord::ProcessReadMemoryElement(InjectionRecord* const records, const size_t elementIndex, const ADDRINT accessedAddress IF_COMMA_LSBDROPPED(const bool reverseLSBDrop/*=true*/)) {
    uint8_t status = records[elementIndex].errorStatus;

    if (status != ErrorStatus::None) {
        switch (status) {
            case ErrorStatus::Read:
                this->ReverseFaultyRead(elementIndex, accessedAddress);
                records[elementIndex].errorStatus = ErrorStatus::None;
                status = ErrorStatus::None;
                break;
            case ErrorStatus::Write:
                this->ApplyWriteFault(elementIndex, accessedAddress);
                records[elementIndex].errorStatus = ErrorStatus::None;
                status = ErrorStatus::None;
                break;
            #if LSB_DROPPING
            case ErrorStatus::LSBDrop:
                if (reverseLSBDrop) {
                    this->ReverseFaultyRead(elementIndex, accessedAddress);
                    records[elementIndex].errorStatus = ErrorStatus::None;
                    status = ErrorStatus::None;
                }
                break;
            #endif
            default:
                break;
        }
    }

    #if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
        this->ApplyPassiveFault(elementIndex, accessedAddress);
        #if LSB_DROPPING
            status = records[elementIndex].errorStatus;
        #endif
    #endif

    return status;
}

#if !DISTANCE_BASED_FAULT_INJECTOR
	void ApproximateBufferArrayRecord::InjectReadMemoryElement(const ADDRINT accessedAddress, const ErrorType readBer
		#if LSB_DROPPING
			, const uint8_t currentErrorStatus
			, const bool hasLSBDropping
		#endif
		IF_COMMA_LOGGING_FAULTS(ErrorCountsByBitType errorCountsByBit)) {
			
		ApproximateBufferArrayRecord* backupTarget = this;
		#if LSB_DROPPING
			if (hasLSBDropping && currentErrorStatus == ErrorStatus::LSBDrop) {
				backupTarget = nullptr;
			}
		#endif

		this->m_faultInjector.InjectFault(
			reinterpret_cast<uint8_t*>(accessedAddress),
			readBer,
			backupTarget
			IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
	}
#endif

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    const bool shouldInject = this->GetShouldInject(ErrorCategory::Write, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, accessSize);

#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
    const auto idx                 = this->GetIndexingParams();
    const size_t firstElementIndex = idx.GetIndex(initialAddress);
    const size_t endElementIndex   = idx.GetIndex(initialAddress + accessSize);
    InjectionRecord* const records = this->m_records.get();
	
	uint8_t status = ErrorStatus::None;
    if (shouldInject) {
        this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
        this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, endElementIndex);
		status = ErrorStatus::Write;
    }
	for (size_t elementIndex = firstElementIndex; elementIndex < endElementIndex; ++elementIndex) {
		this->ProcessWrittenMemoryElement(records, elementIndex, status, shouldInject);
	}
#else
    if (!shouldInject) {
        const size_t lowest     = this->m_lowestInjectedElement;
        const size_t highestEnd = this->m_highestInjectedElement;
        if (lowest >= highestEnd) {
            return;
        }

        const auto idx                 = this->GetIndexingParams();
        const size_t firstElementIndex = idx.GetIndex(initialAddress);
        const size_t endElementIndex   = idx.GetIndex(initialAddress + accessSize);

        const size_t clampedStart = std::max(firstElementIndex, lowest);
        const size_t clampedEnd   = std::min(endElementIndex, highestEnd);
        if (clampedStart < clampedEnd) {
            InjectionRecord* const records = this->m_records.get();
            for (size_t elementIndex = clampedStart; elementIndex < clampedEnd; ++elementIndex) {
                this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::None, false);
            }
        }
        return;
    }

    const auto idx                 = this->GetIndexingParams();
    const size_t firstElementIndex = idx.GetIndex(initialAddress);
    const size_t endElementIndex   = idx.GetIndex(initialAddress + accessSize);

    this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
    this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, endElementIndex);

    InjectionRecord* const records = this->m_records.get();
    for (size_t elementIndex = firstElementIndex; elementIndex < endElementIndex; ++elementIndex) {
        this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::Write, true);
    }
#endif
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryWriteSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
	if (__builtin_expect(this->IsIgnorableMisaligned(accessedAddress, accessSize), 0)) {
		return;
	}

	if ((__builtin_expect(accessSize > this->m_dataSizeInBytes, 0))) {
		this->HandleMemoryWriteSIMD(accessedAddress, accessSize, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
		return;
	}
	
	this->HandleMemoryWriteSingleElementUnsafe(accessedAddress, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
}

void ApproximateBufferArrayRecord::HandleMemoryWriteSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    const bool shouldInject = this->GetShouldInject(ErrorCategory::Write, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, this->m_dataSizeInBytes);

	#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
		const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);

		if (shouldInject) {
			this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, elementIndex);
			this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex + 1);
			this->ProcessWrittenMemoryElement(this->m_records.get(), elementIndex, ErrorStatus::Write, true);
		} else {
			this->ProcessWrittenMemoryElement(this->m_records.get(), elementIndex, ErrorStatus::None, false);
		}
	#else
		if (!shouldInject) {
			const size_t lowest     = this->m_lowestInjectedElement;
			const size_t highestEnd = this->m_highestInjectedElement;
			if (lowest >= highestEnd) {
				return;
			}

			const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);
			if ((elementIndex - lowest) < (highestEnd - lowest)) {
				this->ProcessWrittenMemoryElement(this->m_records.get(), elementIndex, ErrorStatus::None, false);
			}
			return;
		}

		const size_t elementIndex      = this->GetIndexFromAddress(accessedAddress);
		this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, elementIndex);
		this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex + 1);
		this->ProcessWrittenMemoryElement(this->m_records.get(), elementIndex, ErrorStatus::Write, true);
	#endif
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const* const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    const bool shouldInject  = this->GetShouldInject(ErrorCategory::Write, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
    const UINT32 numElements = memOpInfo->NumOfElements();

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, this->m_dataSizeInBytes * numElements);

    if (numElements == 0) { return; }

#if ENABLE_PASSIVE_INJECTION && !DISTANCE_BASED_FAULT_INJECTOR
    InjectionRecord* const records = this->m_records.get();
    const auto idx                 = this->GetIndexingParams();

    if (shouldInject) {
        size_t lowest     = this->m_lowestInjectedElement;
        size_t highestEnd = this->m_highestInjectedElement;

        for (UINT32 i = 0; i < numElements; ++i) {
            const size_t elementIndex = idx.GetIndex(memOpInfo->ElementAddress(i));
            lowest     = std::min(lowest, elementIndex);
            highestEnd = std::max(highestEnd, elementIndex + 1);
            this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::Write, true);
        }

        this->m_lowestInjectedElement  = lowest;
        this->m_highestInjectedElement = highestEnd;
    } else {
        for (UINT32 i = 0; i < numElements; ++i) {
            const size_t elementIndex = idx.GetIndex(memOpInfo->ElementAddress(i));
            this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::None, false);
        }
    }
#else
    if (!shouldInject) {
        const size_t lowest     = this->m_lowestInjectedElement;
        const size_t highestEnd = this->m_highestInjectedElement;
        if (lowest >= highestEnd) {
            return;
        }

        InjectionRecord* const records = this->m_records.get();
        const auto idx                 = this->GetIndexingParams();
        const size_t dirtySpan         = highestEnd - lowest;

        for (UINT32 i = 0; i < numElements; ++i) {
            const size_t elementIndex = idx.GetIndex(memOpInfo->ElementAddress(i));
            if ((elementIndex - lowest) < dirtySpan) {
                this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::None, false);
            }
        }
        return;
    }

    size_t lowest                  = this->m_lowestInjectedElement;
    size_t highestEnd              = this->m_highestInjectedElement;
    InjectionRecord* const records = this->m_records.get();
    const auto idx                 = this->GetIndexingParams();

    for (UINT32 i = 0; i < numElements; ++i) {
        const size_t elementIndex = idx.GetIndex(memOpInfo->ElementAddress(i));
        lowest     = std::min(lowest, elementIndex);
        highestEnd = std::max(highestEnd, elementIndex + 1);
        this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::Write, true);
    }

    this->m_lowestInjectedElement  = lowest;
    this->m_highestInjectedElement = highestEnd;
#endif
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    const bool shouldInject = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
    const size_t dataSize = this->m_dataSizeInBytes;

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, accessSize);

	#if DISTANCE_BASED_FAULT_INJECTOR || !ENABLE_PASSIVE_INJECTION
		auto resolveDirtyRange = [&]() {
			const size_t lowest     = this->m_lowestInjectedElement;
			const size_t highestEnd = this->m_highestInjectedElement;
			if (lowest >= highestEnd) {
				return;
			}

			const auto indexer = this->GetIndexingParams();
			const size_t firstElementIndex = indexer.GetIndex(initialAddress);
			const size_t endElementIndex   = indexer.GetIndex(initialAddress+accessSize);

			const size_t loopStart = std::max(firstElementIndex, lowest);
			const size_t loopEnd   = std::min(endElementIndex, highestEnd);

			if (loopStart < loopEnd) {
				auto* const records    = this->m_records.get();
				ADDRINT currentAddress = initialAddress + (loopStart - firstElementIndex) * dataSize;
				for (size_t idx = loopStart; idx < loopEnd; ++idx, currentAddress += dataSize) {
					this->ProcessReadMemoryElement(records, idx, currentAddress);
				}
			}
		};
	#endif

	#if DISTANCE_BASED_FAULT_INJECTOR
		resolveDirtyRange();

		if (shouldInject) {
			this->m_faultInjector.InjectFault(
				reinterpret_cast<uint8_t*>(initialAddress),
				ErrorCategory::Read,
				static_cast<ssize_t>(accessSize),
				this
				IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
		}
	#else
		if (!shouldInject) {
			#if ENABLE_PASSIVE_INJECTION
				const size_t firstElementIndex = this->GetIndexFromAddress(initialAddress);
				auto* const records            = this->m_records.get();
				ADDRINT currentAddress         = initialAddress;
				const ADDRINT finalAddress     = initialAddress + accessSize;

				for (size_t idx = firstElementIndex; currentAddress < finalAddress; ++idx, currentAddress += dataSize) {
					this->ProcessReadMemoryElement(records, idx, currentAddress);
				}
			#else
				resolveDirtyRange();
			#endif
			return;
		}

		// Hoist readBer, hasLSBDropping, and errorCountsByBit once outside the SIMD loop
		auto injectLoop = [&](const auto readBer
							#if LSB_DROPPING
								, const bool hasLSBDropping
							#endif
							IF_COMMA_LOGGING_FAULTS(auto&& errorCountsByBit))
		{
			const ADDRINT finalAddress = initialAddress + accessSize;

			#if ENABLE_PASSIVE_INJECTION
				const size_t firstElementIndex = this->GetIndexFromAddress(initialAddress);
				auto* const records            = this->m_records.get();
				ADDRINT currentAddress         = initialAddress;

				for (size_t idx = firstElementIndex; currentAddress < finalAddress; ++idx, currentAddress += dataSize) {
					#if LSB_DROPPING
						const uint8_t statusAfter =
					#endif
						this->ProcessReadMemoryElement(records, idx, currentAddress);

					this->InjectReadMemoryElement(
						currentAddress, readBer
						#if LSB_DROPPING
							, statusAfter, hasLSBDropping
						#endif
						IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
				}
			#else
				const size_t lowest     = this->m_lowestInjectedElement;
				const size_t highestEnd = this->m_highestInjectedElement;

				if (lowest < highestEnd) {
					const size_t firstElementIndex = this->GetIndexFromAddress(initialAddress);
					const size_t dirtySpan         = highestEnd - lowest;
					auto* const records            = this->m_records.get();
					ADDRINT currentAddress         = initialAddress;

					for (size_t idx = firstElementIndex; currentAddress < finalAddress; ++idx, currentAddress += dataSize) {
						#if LSB_DROPPING
							uint8_t statusAfter = ErrorStatus::None;
						#endif
						if ((idx - lowest) < dirtySpan) {
							#if LSB_DROPPING
								statusAfter =
							#endif
								this->ProcessReadMemoryElement(records, idx, currentAddress);
						}
						this->InjectReadMemoryElement(
							currentAddress, readBer
							#if LSB_DROPPING
								, statusAfter, hasLSBDropping
							#endif
							IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
					}
				} else {
					for (ADDRINT currentAddress = initialAddress; currentAddress < finalAddress; currentAddress += dataSize) {
						this->InjectReadMemoryElement(
							currentAddress, readBer
							#if LSB_DROPPING
								, ErrorStatus::None, hasLSBDropping
							#endif
							IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
					}
				}
			#endif
		};

		injectLoop(
			this->m_faultInjector.GetBer(ErrorCategory::Read)
			#if LSB_DROPPING
				, this->m_faultInjector.HasLSBDropping()
			#endif
			IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
	#endif
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    if (__builtin_expect(this->IsIgnorableMisaligned(accessedAddress, accessSize), 0)) {
        return;
    }

    if (__builtin_expect(accessSize > this->m_dataSizeInBytes, 0)) {
        this->HandleMemoryReadSIMD(accessedAddress, accessSize, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
        return;
    }

	this->HandleMemoryReadSingleElementUnsafe(accessedAddress, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
}

void ApproximateBufferArrayRecord::HandleMemoryReadSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    const bool shouldInject = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
    const size_t dataSize = this->m_dataSizeInBytes;

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, dataSize);

	const size_t lowest     = this->m_lowestInjectedElement;
	const size_t highestEnd = this->m_highestInjectedElement;

	#if DISTANCE_BASED_FAULT_INJECTOR
		if (lowest < highestEnd) {
			const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);
			if ((elementIndex - lowest) < (highestEnd - lowest)) {
				this->ProcessReadMemoryElement(this->m_records.get(), elementIndex, accessedAddress);
			}
		}

		if (shouldInject) {
			this->m_faultInjector.InjectFault(
				reinterpret_cast<uint8_t*>(accessedAddress),
				ErrorCategory::Read,
				static_cast<ssize_t>(dataSize),
				this
				IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
		}
	#else
		#if LSB_DROPPING
			uint8_t statusAfter = ErrorStatus::None;
		#endif

		#if ENABLE_PASSIVE_INJECTION
			const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);
			#if LSB_DROPPING
				statusAfter =
			#endif
				this->ProcessReadMemoryElement(this->m_records.get(), elementIndex, accessedAddress);
		#else
			if (lowest < highestEnd) {
				const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);
				if ((elementIndex - lowest) < (highestEnd - lowest)) {
					#if LSB_DROPPING
						statusAfter =
					#endif
						this->ProcessReadMemoryElement(this->m_records.get(), elementIndex, accessedAddress);
				}
			}
		#endif

		if (shouldInject) {
			this->InjectReadMemoryElement(
				accessedAddress,
				this->m_faultInjector.GetBer(ErrorCategory::Read)
				#if LSB_DROPPING
					, statusAfter, this->m_faultInjector.HasLSBDropping()
				#endif
				IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
		}
	#endif
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const* const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    const UINT32 numElements = memOpInfo->NumOfElements();
    const bool shouldInject  = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
    const size_t dataSize    = this->m_dataSizeInBytes;

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, dataSize * numElements);

	#if DISTANCE_BASED_FAULT_INJECTOR || !ENABLE_PASSIVE_INJECTION
		const size_t lowest     = this->m_lowestInjectedElement;
		const size_t highestEnd = this->m_highestInjectedElement;
		const bool hasDirty     = lowest < highestEnd;

		if (!shouldInject && !hasDirty) {
			return;
		}
	#endif

    // memOpInfo->NumOfElements() > 0 already checked
    if (!shouldInject) {
        auto* const records = this->m_records.get();
        const auto indexer  = this->GetIndexingParams();

    #if DISTANCE_BASED_FAULT_INJECTOR || !ENABLE_PASSIVE_INJECTION
        const size_t dirtySpan = highestEnd - lowest;
        UINT32 i = 0;
        do {
            const ADDRINT addr = memOpInfo->ElementAddress(i);
            const size_t idx   = indexer.GetIndex(addr);
            if ((idx - lowest) < dirtySpan) {
                this->ProcessReadMemoryElement(records, idx, addr);
            }
        } while (++i < numElements);
    #else
        UINT32 i = 0;
        do {
            const ADDRINT addr = memOpInfo->ElementAddress(i);
            this->ProcessReadMemoryElement(records, indexer.GetIndex(addr), addr);
        } while (++i < numElements);
    #endif
        return;
    }

    auto runInjectPasses = [&](auto&& injectElement) {
    #if DISTANCE_BASED_FAULT_INJECTOR || !ENABLE_PASSIVE_INJECTION
        // Fast path: buffer is clean — skip Pass 1, records, indexer, and stack buffer
        if (!hasDirty) {
            UINT32 i = 0;
            do {
                injectElement(memOpInfo->ElementAddress(i)
                              #if !DISTANCE_BASED_FAULT_INJECTOR && LSB_DROPPING
                                  , ErrorStatus::None
                              #endif
                             );
            } while (++i < numElements);
            return;
        }
    #endif

        // x86-64 AVX2/AVX-512 gathers have at most 16 lanes //TODO: check in the future
        constexpr UINT32 kMaxGatherLanes = 16;
        ADDRINT addrs[kMaxGatherLanes];
    #if !DISTANCE_BASED_FAULT_INJECTOR && LSB_DROPPING
        uint8_t statuses[kMaxGatherLanes];
    #endif

        auto* const records = this->m_records.get();
        const auto indexer  = this->GetIndexingParams();

        // Pass 1: process/revert all prior errors and cache lane addresses
    #if DISTANCE_BASED_FAULT_INJECTOR || !ENABLE_PASSIVE_INJECTION
        const size_t dirtySpan = highestEnd - lowest;
        UINT32 i = 0;
        do {
            const ADDRINT addr = memOpInfo->ElementAddress(i);
            addrs[i]           = addr;
            const size_t idx   = indexer.GetIndex(addr);

            #if !DISTANCE_BASED_FAULT_INJECTOR && LSB_DROPPING
                uint8_t statusAfter = ErrorStatus::None;
            #endif
            if ((idx - lowest) < dirtySpan) {
                #if !DISTANCE_BASED_FAULT_INJECTOR && LSB_DROPPING
                    statusAfter =
                #endif
                    this->ProcessReadMemoryElement(records, idx, addr);
            }
            #if !DISTANCE_BASED_FAULT_INJECTOR && LSB_DROPPING
                statuses[i] = statusAfter;
            #endif
        } while (++i < numElements);
    #else
        UINT32 i = 0;
        do {
            const ADDRINT addr = memOpInfo->ElementAddress(i);
            addrs[i]           = addr;
            #if LSB_DROPPING
                statuses[i] =
            #endif
                this->ProcessReadMemoryElement(records, indexer.GetIndex(addr), addr);
        } while (++i < numElements);
    #endif

        // Pass 2: inject new read faults using cached addresses (no extra virtual calls)
        i = 0;
        do {
            injectElement(addrs[i]
                          #if !DISTANCE_BASED_FAULT_INJECTOR && LSB_DROPPING
                              , statuses[i]
                          #endif
                         );
        } while (++i < numElements);
    };

#if DISTANCE_BASED_FAULT_INJECTOR
    auto runDistanceInject = [&](const ssize_t injectSize
                                 IF_COMMA_LOGGING_FAULTS(auto&& errorCountsByBit)) {
        runInjectPasses([&](const ADDRINT addr) {
            this->m_faultInjector.InjectFault(
                reinterpret_cast<uint8_t*>(addr),
                ErrorCategory::Read,
                injectSize,
                this
                IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
        });
    };

    runDistanceInject(
        static_cast<ssize_t>(dataSize)
        IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
#else
    auto runBerInject = [&](const auto readBer
                            #if LSB_DROPPING
                                , const bool hasLSBDropping
                            #endif
                            IF_COMMA_LOGGING_FAULTS(auto&& errorCountsByBit)) {
        runInjectPasses([&](const ADDRINT addr
                            #if LSB_DROPPING
                                , const uint8_t statusAfter
                            #endif
                           ) {
            this->InjectReadMemoryElement(addr, readBer
										#if LSB_DROPPING
											, statusAfter, hasLSBDropping
										#endif
										IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
        });
    };

    runBerInject(
        this->m_faultInjector.GetBer(ErrorCategory::Read)
        #if LSB_DROPPING
            , this->m_faultInjector.HasLSBDropping()
        #endif
        IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
#endif
}