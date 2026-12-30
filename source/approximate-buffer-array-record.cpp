/* ==================================================================== */
/* Long Term Approximate Buffer											*/
/* ==================================================================== */

#include "approximate-buffer-array-record.h"
#include "target-instrumentation.h"

namespace BorrowedMemory {
	//if LONG_TERM_BUFFER
		InjectionRecordPool g_injectionRecords;
		ReadBackupsPool g_readBackups;
	//#endif
}

//WAS LOCKED
ApproximateBufferArrayRecord::ApproximateBufferArrayRecord(
	const ADDRINT start_address,
	const ADDRINT end_address,
	const int64_t id,
	const int64_t creationPeriod,
	const size_t dataSizeInBytes,
	const InjectionConfigurationReference& injectorCfg)
	: ApproximateBuffer(start_address, end_address, id, creationPeriod, dataSizeInBytes, injectorCfg),
	  m_numElements(this->GetNumberOfElements())
{
	this->m_recordsBucket     = BorrowedMemory::InjectionRecordPool::BucketFor(this->m_numElements, this->m_recordsRoundedCap);
	this->m_readBackupsBucket = BorrowedMemory::ReadBackupsPool::BucketFor(this->m_numElements * this->m_minimumReadBackupSize, this->m_readBackupsRoundedCap);

	this->m_lowestInjectedElement  = this->m_numElements;
	this->m_highestInjectedElement = 0;
	this->AcquireSlabsFromPool();

	#if LSB_DROPPING
		this->m_backupMaskKernel = SimdBufferKernels::SelectBackupMaskKernel(
			this->m_dataSizeInBytes, this->m_minimumReadBackupSize);
	#endif
	this->m_restoreSpansKernel = SimdBufferKernels::SelectRestoreSpansKernel(
		this->m_dataSizeInBytes, this->m_minimumReadBackupSize);
}

ApproximateBufferArrayRecord::~ApproximateBufferArrayRecord() {
	if (this->m_inRetentionCache) {
		this->UnlinkFromRetentionCache();
	}
	ApproximateBufferArrayRecord::RetireBuffer(false);
}

//MUST LOCK
void ApproximateBufferArrayRecord::InitializeRecordsAndBackups(const int64_t /*period*/) {
	this->m_lowestInjectedElement  = this->m_numElements;
	this->m_highestInjectedElement = 0;
	this->m_dirtySpans.clear();
	this->m_dirtyWriteSpans.clear();
	this->m_dirtyListOverflow      = false;
	this->m_dirtyWriteListOverflow = false;
	this->m_hasDirtyWrites         = false;

	if (__builtin_expect(this->m_inRetentionCache, 1)) {
		this->UnlinkFromRetentionCache();
	} else {
		this->AcquireSlabsFromPool();
	}
}

//MUST LOCK
void ApproximateBufferArrayRecord::GiveAwayRecordsAndBackups(const bool giveAwayRecords) {
	if (__builtin_expect(giveAwayRecords, 1)) {
		if (__builtin_expect(this->m_records != nullptr, 1)) {
			this->PushToRetentionCache();
		}
	} else {
		if (this->m_inRetentionCache) {
			this->UnlinkFromRetentionCache();
		}
		this->m_records.reset();
		this->m_readBackups.reset();
	}
}

void ApproximateBufferArrayRecord::FlushActiveErrorsToMemory() {
	const size_t lowest     = this->m_lowestInjectedElement;
	const size_t highestEnd = this->m_highestInjectedElement;

	if (lowest < highestEnd) {
		auto* const records    = this->m_records.get();
		const size_t dataSize  = this->m_dataSizeInBytes;
		const ADDRINT baseAddr = this->initial();

		// Pass 1: Drain all pending ErrorStatus::Write runs (leaves Read/LSBDrop untouched)
		if (__builtin_expect(this->m_hasDirtyWrites, 0)) {
			if (__builtin_expect(!this->m_dirtyWriteListOverflow, 1)) {
				for (const DirtySpan& span : this->m_dirtyWriteSpans) {
					this->FlushPendingWritesInRange(
						span.start,
						static_cast<size_t>(span.start) + span.len,
						baseAddr + static_cast<size_t>(span.start) * dataSize,
						dataSize);
				}
			} else {
				this->FlushPendingWritesInRange(
					lowest, highestEnd, baseAddr + lowest * dataSize, dataSize);
			}
		}

		// Pass 2: Restore all remaining Read/LSBDrop faults (all Write bytes are now None)
		if (__builtin_expect(!this->m_dirtyListOverflow, 1)) {
			if (!this->m_dirtySpans.empty()) {
				if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
					this->m_restoreSpansKernel(
						this->m_dirtySpans,
						reinterpret_cast<uint8_t*>(baseAddr),
						this->m_readBackups.get(),
						reinterpret_cast<uint8_t*>(records),
						dataSize,
						this->m_minimumReadBackupSize);
				} else {
					for (const DirtySpan& span : this->m_dirtySpans) {
						const size_t end = static_cast<size_t>(span.start) + span.len;
						for (size_t i = span.start; i < end; ++i) {
							if (records[i].errorStatus != ErrorStatus::None) {
								this->ReverseFaultyRead(i, baseAddr + i * dataSize);
								records[i].errorStatus = ErrorStatus::None;
							}
						}
					}
				}
			}
		} else {
			if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
				size_t i = lowest;

				#if defined(__AVX2__)
				const __m256i zero = _mm256_setzero_si256();
				for (; i + 32 <= highestEnd; i += 32) {
					const __m256i chunk = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&records[i]));
					uint32_t nonZeroMask = ~static_cast<uint32_t>(
						_mm256_movemask_epi8(_mm256_cmpeq_epi8(chunk, zero)));
					while (nonZeroMask != 0) {
						const size_t elem = i + static_cast<unsigned>(__builtin_ctz(nonZeroMask));
						this->ReverseFaultyRead(elem, baseAddr + elem * dataSize);
						records[elem].errorStatus = ErrorStatus::None;
						nonZeroMask &= (nonZeroMask - 1);
					}
				}
				#elif defined(__SSE2__)
				const __m128i zero = _mm_setzero_si128();
				for (; i + 16 <= highestEnd; i += 16) {
					const __m128i chunk = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&records[i]));
					uint32_t nonZeroMask = static_cast<uint32_t>(
						_mm_movemask_epi8(_mm_cmpeq_epi8(chunk, zero))) ^ 0xFFFFu;
					while (nonZeroMask != 0) {
						const size_t elem = i + static_cast<unsigned>(__builtin_ctz(nonZeroMask));
						this->ReverseFaultyRead(elem, baseAddr + elem * dataSize);
						records[elem].errorStatus = ErrorStatus::None;
						nonZeroMask &= (nonZeroMask - 1);
					}
				}
				#else
				for (; i + 8 <= highestEnd; i += 8) {
					uint64_t word;
					std::memcpy(&word, &records[i], sizeof(word));
					if (word == 0) { continue; }
					for (size_t k = 0; k < 8; ++k) {
						if (records[i + k].errorStatus != ErrorStatus::None) {
							this->ReverseFaultyRead(i + k, baseAddr + (i + k) * dataSize);
							records[i + k].errorStatus = ErrorStatus::None;
						}
					}
				}
				#endif

				for (; i < highestEnd; ++i) {
					if (records[i].errorStatus != ErrorStatus::None) {
						this->ReverseFaultyRead(i, baseAddr + i * dataSize);
						records[i].errorStatus = ErrorStatus::None;
					}
				}
			} else {
				ADDRINT address = baseAddr + lowest * dataSize;
				for (size_t i = lowest; i < highestEnd; ++i, address += dataSize) {
					if (records[i].errorStatus != ErrorStatus::None) {
						this->ReverseFaultyRead(i, address);
						records[i].errorStatus = ErrorStatus::None;
					}
				}
			}
		}
	}

	this->m_lowestInjectedElement  = this->m_numElements;
	this->m_highestInjectedElement = 0;
	this->m_dirtySpans.clear();
	this->m_dirtyWriteSpans.clear();
	this->m_dirtyListOverflow      = false;
	this->m_dirtyWriteListOverflow = false;
	this->m_hasDirtyWrites         = false;
}

//WAS LOCKED
bool ApproximateBufferArrayRecord::RetireBuffer(const bool giveAwayRecords) {
	if (this->m_isActive >= 1) {
		this->m_isActive--;
		if (this->m_isActive == 0) {
			this->FlushActiveErrorsToMemory();
			this->GiveAwayRecordsAndBackups(giveAwayRecords);
			return true;
		}
		return false;
	}
	return true;
}

#if ENABLE_PASSIVE_INJECTION
void ApproximateBufferArrayRecord::ApplyPassiveTime(
	const uint64_t elapsedTime,
	const bool isPreciseTime,
	const bool isThreadInjectionEnabled)
{
	if (__builtin_expect(elapsedTime == 0, 0)) {
		return;
	}

	const bool isApproximateInterval = !isPreciseTime && isThreadInjectionEnabled;
	this->m_periodLog.IncreasePassiveTime(isApproximateInterval IF_COMMA_PIN_LOCKED(true), elapsedTime);

	if (!isApproximateInterval || !this->m_faultInjector.isInjectable(ErrorCategory::Passive)) {
		return;
	}

	// 1. Commit pending permanent write faults and restore temporary read/LSB-drop backups
	this->FlushActiveErrorsToMemory();

	// 2. Apply permanent non-LSB-dropped passive errors directly to memory
	this->m_faultInjector.InjectPassiveBatch(
		reinterpret_cast<uint8_t*>(this->initial()),
		this->m_numElements,
		this->m_dataSizeInBytes,
		elapsedTime
		IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Passive)));
}
#endif

//WAS LOCKED
void ApproximateBufferArrayRecord::ReactivateBuffer(const int64_t period) {
	if (__builtin_expect(this->m_isActive == 0, 1)) {
		this->ResetOrRestorePeriodLog(period);
		this->m_lowestInjectedElement  = this->m_numElements;
		this->m_highestInjectedElement = 0;
		if (__builtin_expect(this->m_inRetentionCache, 1)) {
			this->UnlinkFromRetentionCache();
		} else {
			this->AcquireSlabsFromPool();
		}
	}

	this->m_isActive++;
}

#if ENABLE_FAST_READ_SKIP
	void ApproximateBufferArrayRecord::TryArmFastReadSkip(const bool isThreadInjectionEnabled) {
		if (this->m_lowestInjectedElement < this->m_highestInjectedElement) {
			#if ENABLE_READ_THEN_STATS
				++g_readStats.tryArmDirty;
			#endif
			return;
		}
		this->TryArmFastReadSkipForRange(isThreadInjectionEnabled, this->initial(), 0);
	}

	void ApproximateBufferArrayRecord::TryArmFastReadSkipForRange(
		const bool isThreadInjectionEnabled,
		const ADDRINT accessStart,
		const uint32_t accessSize)
	{
		if (!this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled)) {
			return;
		}
		#if LSB_DROPPING
			if (this->m_faultInjector.HasLSBDropping()) {
				return;
			}
		#endif

		const auto indexer = this->GetIndexingParams();
		if (!indexer.isPowerOfTwoSize || indexer.dataSizeInBytes > 8) {
			return;
		}

		const ADDRINT bufBase = this->initial();
		const ADDRINT bufEnd  = this->final();

		ADDRINT armBase = bufBase;
		ADDRINT armEnd  = bufEnd;

		const size_t lowest     = this->m_lowestInjectedElement;
		const size_t highestEnd = this->m_highestInjectedElement;

		if (lowest < highestEnd) {
			// Assumes indexer.GetIndex(addr) is (addr - this->initial()) >> indexer.dataSizeShift
			const ADDRINT dirtyStart = bufBase + (static_cast<ADDRINT>(lowest)     << indexer.dataSizeShift);
			const ADDRINT dirtyEnd   = bufBase + (static_cast<ADDRINT>(highestEnd) << indexer.dataSizeShift);

			const ADDRINT clampedDirtyStart = (dirtyStart < bufEnd) ? dirtyStart : bufEnd;
			const ADDRINT clampedDirtyEnd   = (dirtyEnd   < bufEnd) ? dirtyEnd   : bufEnd;
			const ADDRINT accessEnd         = accessStart + accessSize;

			if (accessStart >= clampedDirtyEnd) {
				// Strictly in the clean tail [clampedDirtyEnd, bufEnd)
				armBase = clampedDirtyEnd;
				armEnd  = bufEnd;
			} else if (accessEnd <= clampedDirtyStart) {
				// Strictly in the clean head [bufBase, clampedDirtyStart)
				armBase = bufBase;
				#if CAUTIOUS_RANGE_CHECK
					armEnd = clampedDirtyStart;
				#else
					// Without upper-bound check in CheckOrFastSkipReadSIMD, trim by
					// (max SIMD access size - 1) so no fast-skipped load overhangs dirtyStart.
					constexpr ADDRINT kMaxSimdAccessBytes = 64;
					if (clampedDirtyStart > bufBase + (kMaxSimdAccessBytes - 1)) {
						armEnd = clampedDirtyStart - (kMaxSimdAccessBytes - 1);
					} else {
						armEnd = bufBase;
					}
				#endif
			} else if (accessEnd >= clampedDirtyEnd && clampedDirtyEnd < bufEnd) {
				// Current read just injected at the top edge of the dirty span while scanning forward:
				// proactively arm the clean tail ahead of it.
				armBase = clampedDirtyEnd;
				armEnd  = bufEnd;
			} else {
				#if ENABLE_READ_THEN_STATS
					++g_readStats.tryArmDirty;
				#endif
				return;
			}

			if (armEnd <= armBase) {
				#if ENABLE_READ_THEN_STATS
					++g_readStats.tryArmDirty;
				#endif
				return;
			}
		}

		const uint64_t elemsAvailable = this->m_faultInjector.GetFastReadSkipElements();
		if (elemsAvailable > 0) {
			#if ENABLE_READ_THEN_STATS
				++g_readStats.tryArmArmed;
			#endif
			FastReadSkip::ArmSlot(this, armBase, armEnd - armBase, elemsAvailable, indexer.dataSizeShift);
		} else {
			#if ENABLE_READ_THEN_STATS
				++g_readStats.tryArmZeroBudget;
			#endif
		}
	}
#endif

uint8_t* ApproximateBufferArrayRecord::GetBackupAddressFromIndex(const size_t index) const {
	return &(this->m_readBackups[index * this->m_minimumReadBackupSize]);
}

//MUST LOCK, remember to change error status later
void ApproximateBufferArrayRecord::ReverseFaultyRead(const size_t elementIndex, const ADDRINT accessedAddress) {
	// LSBDropped: status chacked beforehand 
	HalfOpenRange::CopySmall(this->GetBackupAddressFromIndex(elementIndex), this->m_minimumReadBackupSize, reinterpret_cast<uint8_t*>(accessedAddress));
}

//MUST LOCK
void ApproximateBufferArrayRecord::ApplyWriteFault(const size_t elementIndex, const ADDRINT accessedAddress) {
	this->m_faultInjector.InjectFault<ErrorCategory::Write>(
		reinterpret_cast<uint8_t*>(accessedAddress),
		nullptr
		IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Write)));
}

//MUST LOCK
void ApproximateBufferArrayRecord::BackupReadData(uint8_t* const data IF_COMMA_LSBDROPPED(const bool isLSBDrop/*= false*/)) {
    const size_t elementIndex = this->GetIndexFromAddress(reinterpret_cast<ADDRINT>(data));
    uint8_t* const backupAddress = this->GetBackupAddressFromIndex(elementIndex);
    HalfOpenRange::CopySmall(data, this->m_minimumReadBackupSize, backupAddress);

    this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, elementIndex);
    this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex + 1);

    if (this->m_records[elementIndex].errorStatus == ErrorStatus::None) {
        this->RecordDirtySpan(elementIndex, 1);
    }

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

    return status;
}


void ApproximateBufferArrayRecord::InjectReadMemoryElement(const ADDRINT accessedAddress
	#if LSB_DROPPING
		, const uint8_t currentErrorStatus
		, const bool hasLSBDropping
	#endif
	IF_COMMA_LOGGING_FAULTS(uint64_t* const __restrict__ errorCountsByBit))
{
	ApproximateBufferArrayRecord* backupTarget = this;
	#if LSB_DROPPING
		if (hasLSBDropping && currentErrorStatus == ErrorStatus::LSBDrop) {
			backupTarget = nullptr;
		}
	#endif

	this->m_faultInjector.InjectFault<ErrorCategory::Read>(
		reinterpret_cast<uint8_t*>(accessedAddress),
		backupTarget
		IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
}


//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryWriteSIMD(
    const ADDRINT initialAddress,
    const uint32_t accessSize,
    const bool isThreadInjectionEnabled
    IF_COMMA_PIN_LOCKED(const bool isBufferInThread))
{
    const bool shouldInject = this->GetShouldInject(ErrorCategory::Write, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, accessSize);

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
            if constexpr (sizeof(InjectionRecord) == 1) {
                std::memset(reinterpret_cast<uint8_t*>(&records[clampedStart]), ErrorStatus::None, clampedEnd - clampedStart);
            } else {
                for (size_t elementIndex = clampedStart; elementIndex < clampedEnd; ++elementIndex) {
                    records[elementIndex].errorStatus = ErrorStatus::None;
                }
            }
        }
        return;
    }

    const auto idx                 = this->GetIndexingParams();
    const size_t firstElementIndex = idx.GetIndex(initialAddress);
    const size_t endElementIndex   = idx.GetIndex(initialAddress + accessSize);
    const size_t numElements       = endElementIndex - firstElementIndex;
    if (__builtin_expect(numElements == 0, 0)) {
        return;
    }

    this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
    this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, endElementIndex);
    this->m_hasDirtyWrites         = true;
    this->RecordDirtyWriteSpan(firstElementIndex, numElements);

    InjectionRecord* const records = this->m_records.get();
    if constexpr (sizeof(InjectionRecord) == 1) {
        std::memset(reinterpret_cast<uint8_t*>(&records[firstElementIndex]), ErrorStatus::Write, numElements);
    } else {
        for (size_t elementIndex = firstElementIndex; elementIndex < endElementIndex; ++elementIndex) {
            records[elementIndex].errorStatus = ErrorStatus::Write;
        }
    }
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

void ApproximateBufferArrayRecord::HandleMemoryWriteSingleElementUnsafe(
	const ADDRINT accessedAddress,
	const bool isThreadInjectionEnabled
	IF_COMMA_PIN_LOCKED(const bool isBufferInThread))
{
	const bool shouldInject = this->GetShouldInject(ErrorCategory::Write, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));

	this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, this->m_dataSizeInBytes);

	if (!shouldInject) {
		const size_t lowest     = this->m_lowestInjectedElement;
		const size_t highestEnd = this->m_highestInjectedElement;
		if (lowest >= highestEnd) {
			return;
		}

		const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);
		if ((elementIndex - lowest) < (highestEnd - lowest)) {
			this->m_records[elementIndex].errorStatus = ErrorStatus::None;
		}
		return;
	}

	const size_t elementIndex      = this->GetIndexFromAddress(accessedAddress);
	this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, elementIndex);
	this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex + 1);
	this->m_hasDirtyWrites         = true;
	this->RecordDirtyWriteSpan(elementIndex, 1);
	this->m_records[elementIndex].errorStatus = ErrorStatus::Write;
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryWriteScattered(
    IMULTI_ELEMENT_OPERAND const* const memOpInfo,
    const bool isThreadInjectionEnabled
    IF_COMMA_PIN_LOCKED(const bool isBufferInThread))
{
    const bool shouldInject  = this->GetShouldInject(ErrorCategory::Write, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
    const UINT32 numElements = memOpInfo->NumOfElements();

    this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, this->m_dataSizeInBytes * numElements);

    if (numElements == 0) { return; }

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
                records[elementIndex].errorStatus = ErrorStatus::None;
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
        this->RecordDirtyWriteSpan(elementIndex, 1);
        records[elementIndex].errorStatus = ErrorStatus::Write;
    }

    this->m_lowestInjectedElement  = lowest;
    this->m_highestInjectedElement = highestEnd;
    this->m_hasDirtyWrites         = true;
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadSIMD(
	const ADDRINT initialAddress,
	const uint32_t accessSize,
	const bool isThreadInjectionEnabled
	IF_COMMA_PIN_LOCKED(const bool isBufferInThread))
{
	const bool shouldInject = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));

	this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, accessSize);

	if (__builtin_expect(accessSize == 0, 0)) {
		return;
	}

	const auto indexer       = this->GetIndexingParams();
	const size_t dataSize    = indexer.dataSizeInBytes;
	const size_t numElements = indexer.isPowerOfTwoSize
		? ((static_cast<size_t>(accessSize) + dataSize - 1) >> indexer.dataSizeShift)
		: ((static_cast<size_t>(accessSize) + dataSize - 1) / dataSize);

	#if ENABLE_READ_THEN_STATS
		if (!shouldInject) {
			++g_readStats.simdNotInjecting;
		} else if (this->m_lowestInjectedElement < this->m_highestInjectedElement) {
			const size_t firstIdx = indexer.GetIndex(initialAddress);
			const bool overlaps =
				(firstIdx < this->m_highestInjectedElement) &&
				((firstIdx + numElements) > this->m_lowestInjectedElement);
			if (overlaps) {
				++g_readStats.simdDirtyOverlap;
			} else {
				++g_readStats.simdDirtyNoOverlap;
			}
		} else {
			++g_readStats.simdClean;
		}
	#endif

	const size_t lowest     = this->m_lowestInjectedElement;
	const size_t highestEnd = this->m_highestInjectedElement;

	if (!shouldInject) {
		if (lowest < highestEnd) {
			const size_t firstElementIndex = indexer.GetIndex(initialAddress);
			const size_t loopStart         = std::max(firstElementIndex, lowest);
			const size_t loopEnd           = std::min(firstElementIndex + numElements, highestEnd);
			if (loopStart < loopEnd) {
				const ADDRINT loopBaseAddr = initialAddress + (loopStart - firstElementIndex) * dataSize;
				if (__builtin_expect(this->m_hasDirtyWrites, 0)) {
					this->FlushPendingWritesInRange(loopStart, loopEnd, loopBaseAddr, dataSize);
				}
				this->ClearReadFaultsInRange(loopStart, loopEnd, loopBaseAddr, dataSize);
			}
		}
		return;
	}

	#if LOG_FAULTS
		decltype(auto) errorCountsByBit = this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read);
	#endif

	#if LSB_DROPPING
		const bool hasLSBDropping = this->m_faultInjector.HasLSBDropping();
		if (hasLSBDropping) {
			const size_t firstElementIndex = indexer.GetIndex(initialAddress);
			const bool canBatchLSB =
				indexer.isPowerOfTwoSize &&
				sizeof(InjectionRecord) == 1 &&
				(static_cast<size_t>(accessSize) == (numElements << indexer.dataSizeShift)) &&
				((initialAddress - this->m_initialAddress) == (firstElementIndex << indexer.dataSizeShift)) &&
				this->m_faultInjector.CanBatchAfterLSBDrop<ErrorCategory::Read>();

			if (__builtin_expect(canBatchLSB, 1)) {
				const uint8_t lsbMask  = this->m_faultInjector.GetLSBDropMask();
				uint8_t* const dataPtr = reinterpret_cast<uint8_t*>(initialAddress);

				const bool overlapsDirty =
					(lowest < highestEnd) &&
					(firstElementIndex < highestEnd) &&
					((firstElementIndex + numElements) > lowest);

				if (__builtin_expect(!overlapsDirty, 1)) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, dataPtr, dataSize, lsbMask);
				} else {
					if (__builtin_expect(this->m_hasDirtyWrites, 0)) {
						const size_t loopStart = std::max(firstElementIndex, lowest);
						const size_t loopEnd   = std::min(firstElementIndex + numElements, highestEnd);
						this->FlushPendingWritesInRange(
							loopStart, loopEnd, initialAddress + (loopStart - firstElementIndex) * dataSize, dataSize);
					}
					this->PrepareLSBDropOverlapRange(firstElementIndex, numElements, dataPtr, dataSize, lsbMask);
				}

				this->m_faultInjector.InjectFaultBatchAfterLSBDrop<ErrorCategory::Read>(
					dataPtr,
					numElements,
					dataSize,
					reinterpret_cast<uint8_t*>(&this->m_records[firstElementIndex]),
					ErrorStatus::Read
					IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
				return;
			}
		}
		const bool canUseBatch = !hasLSBDropping;
	#else
		constexpr bool canUseBatch = true;
	#endif

	if (lowest < highestEnd) {
		const size_t firstElementIndex = indexer.GetIndex(initialAddress);
		const size_t loopStart         = std::max(firstElementIndex, lowest);
		const size_t loopEnd           = std::min(firstElementIndex + numElements, highestEnd);
		if (loopStart < loopEnd) {
			const ADDRINT loopBaseAddr = initialAddress + (loopStart - firstElementIndex) * dataSize;
			if (__builtin_expect(this->m_hasDirtyWrites, 0)) {
				this->FlushPendingWritesInRange(loopStart, loopEnd, loopBaseAddr, dataSize);
			}
			this->ClearReadFaultsInRange(loopStart, loopEnd, loopBaseAddr, dataSize);
		}
	}

	if (__builtin_expect(canUseBatch, 1)) {
		this->m_faultInjector.InjectFaultBatch<ErrorCategory::Read>(
			reinterpret_cast<uint8_t*>(initialAddress),
			numElements,
			dataSize,
			this
			IF_COMMA_LOGGING_FAULTS(errorCountsByBit));

		#if ENABLE_FAST_READ_SKIP
			this->TryArmFastReadSkipForRange(isThreadInjectionEnabled, initialAddress, accessSize);
		#endif
	} else {
		const ADDRINT finalAddress = initialAddress + accessSize;
		for (ADDRINT currentAddress = initialAddress; currentAddress < finalAddress; currentAddress += dataSize) {
			this->InjectReadMemoryElement(
				currentAddress
				#if LSB_DROPPING
					, ErrorStatus::None, hasLSBDropping
				#endif
				IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
		}
	}
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    if (__builtin_expect(this->IsIgnorableMisaligned(accessedAddress, accessSize), 0)) {
        return;
    }

    if (accessSize > this->m_dataSizeInBytes) { //(__builtin_expect(accessSize > this->m_dataSizeInBytes, 0)) {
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

	#if LSB_DROPPING
		uint8_t statusAfter = ErrorStatus::None;
	#endif

	if (lowest < highestEnd) {
		const size_t elementIndex = this->GetIndexFromAddress(accessedAddress);
		if ((elementIndex - lowest) < (highestEnd - lowest)) {
			#if LSB_DROPPING
				statusAfter =
			#endif
				this->ProcessReadMemoryElement(this->m_records.get(), elementIndex, accessedAddress);
		}
	}

	if (shouldInject) {
		this->InjectReadMemoryElement(
			accessedAddress
			#if LSB_DROPPING
				, statusAfter, this->m_faultInjector.HasLSBDropping()
			#endif
			IF_COMMA_LOGGING_FAULTS(this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read)));
	}
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadScattered(
	IMULTI_ELEMENT_OPERAND const* const memOpInfo,
	const bool isThreadInjectionEnabled
	IF_COMMA_PIN_LOCKED(const bool isBufferInThread))
{
	const UINT32 numElements = memOpInfo->NumOfElements();
	const bool shouldInject  = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
	const size_t dataSize    = this->m_dataSizeInBytes;

	this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, dataSize * numElements);

	if (__builtin_expect(numElements == 0, 0)) {
		return;
	}

	const size_t lowest     = this->m_lowestInjectedElement;
	const size_t highestEnd = this->m_highestInjectedElement;
	const bool hasDirty     = lowest < highestEnd;

	if (!shouldInject && !hasDirty) {
		return;
	}

	// Clean-buffer fast path: O(1) skip with ZERO virtual ElementAddress(i) calls
	if (__builtin_expect(!hasDirty, 1)) {
		if (__builtin_expect(this->m_faultInjector.TryConsumeFastSkip<ErrorCategory::Read>(numElements), 1)) {
			return;
		}

		#if LSB_DROPPING
			const bool hasLSBDropping = this->m_faultInjector.HasLSBDropping();
		#endif
		#if LOG_FAULTS
			decltype(auto) errorCountsByBit = this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read);
		#endif

		UINT32 i = 0;
		do {
			this->InjectReadMemoryElement(
				memOpInfo->ElementAddress(i)
				#if LSB_DROPPING
					, ErrorStatus::None, hasLSBDropping
				#endif
				IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
		} while (++i < numElements);
		return;
	}

	// x86-64 AVX2/AVX-512 gathers have at most 16 lanes; larger counts fall back cleanly
	constexpr UINT32 kMaxGatherLanes = 16;
	ADDRINT addrs[kMaxGatherLanes];
	const bool cacheAddrs = shouldInject && (numElements <= kMaxGatherLanes);

	auto* const records    = this->m_records.get();
	const auto indexer     = this->GetIndexingParams();
	const size_t dirtySpan = highestEnd - lowest;

	// Pass 1: resolve dirty lanes (batching pending writes) and cache lane addresses once
	if (__builtin_expect(!this->m_hasDirtyWrites, 1)) {
		UINT32 i = 0;
		do {
			const ADDRINT addr = memOpInfo->ElementAddress(i);
			if (cacheAddrs) {
				addrs[i] = addr;
			}
			const size_t idx = indexer.GetIndex(addr);
			if ((idx - lowest) < dirtySpan) {
				if (__builtin_expect(records[idx].errorStatus != ErrorStatus::None, 0)) {
					this->ReverseFaultyRead(idx, addr);
					records[idx].errorStatus = ErrorStatus::None;
				}
			}
		} while (++i < numElements);
	} else {
		ADDRINT pendingWriteAddrs[kMaxGatherLanes];
		UINT32 pendingWriteCount = 0;

		auto flushPendingWrites = [&]() {
			if (pendingWriteCount == 0) {
				return;
			}
			if (!this->m_faultInjector.TryConsumeFastSkip<ErrorCategory::Write>(pendingWriteCount)) {
				#if LOG_FAULTS
					auto* const writeErrByBit = this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Write);
				#endif
				for (UINT32 k = 0; k < pendingWriteCount; ++k) {
					this->m_faultInjector.InjectFault<ErrorCategory::Write>(
						reinterpret_cast<uint8_t*>(pendingWriteAddrs[k]),
						nullptr
						IF_COMMA_LOGGING_FAULTS(writeErrByBit));
				}
			}
			pendingWriteCount = 0;
		};

		UINT32 i = 0;
		do {
			const ADDRINT addr = memOpInfo->ElementAddress(i);
			if (cacheAddrs) {
				addrs[i] = addr;
			}
			const size_t idx = indexer.GetIndex(addr);
			if ((idx - lowest) < dirtySpan) {
				const uint8_t status = records[idx].errorStatus;
				if (__builtin_expect(status != ErrorStatus::None, 0)) {
					if (status == ErrorStatus::Write) {
						records[idx].errorStatus = ErrorStatus::None;
						pendingWriteAddrs[pendingWriteCount++] = addr;
						if (__builtin_expect(pendingWriteCount == kMaxGatherLanes, 0)) {
							flushPendingWrites();
						}
					} else {
						this->ReverseFaultyRead(idx, addr);
						records[idx].errorStatus = ErrorStatus::None;
					}
				}
			}
		} while (++i < numElements);

		flushPendingWrites();
	}

	if (!shouldInject) {
		return;
	}

	// O(1) read skip: avoids Pass 2 completely when no read fault hits
	if (__builtin_expect(this->m_faultInjector.TryConsumeFastSkip<ErrorCategory::Read>(numElements), 1)) {
		return;
	}

	// Pass 2 (rare fault hit, uninitialized stream, or LSB_DROPPING): reuse cached addresses
	#if LSB_DROPPING
		const bool hasLSBDropping = this->m_faultInjector.HasLSBDropping();
	#endif
	#if LOG_FAULTS
		decltype(auto) errorCountsByBit = this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read);
	#endif

	UINT32 i = 0;
	if (__builtin_expect(cacheAddrs, 1)) {
		do {
			this->InjectReadMemoryElement(
				addrs[i]
				#if LSB_DROPPING
					, ErrorStatus::None, hasLSBDropping
				#endif
				IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
		} while (++i < numElements);
	} else {
		do {
			this->InjectReadMemoryElement(
				memOpInfo->ElementAddress(i)
				#if LSB_DROPPING
					, ErrorStatus::None, hasLSBDropping
				#endif
				IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
		} while (++i < numElements);
	}
}

#if LSB_DROPPING
	void ApproximateBufferArrayRecord::BackupAndMaskLSBDropRange(
		const size_t firstElementIndex,
		const size_t numElements,
		uint8_t* const __restrict__ data,
		const size_t dataSize,
		const uint8_t lsbMask) noexcept
	{
		static_assert(sizeof(InjectionRecord) == 1, "Bulk record writes assume 1-byte InjectionRecord");

		this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
		this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, firstElementIndex + numElements);
		this->RecordDirtySpan(firstElementIndex, numElements);

		const uint64_t packedSizes =
			(static_cast<uint64_t>(dataSize) << 32) |
			static_cast<uint64_t>(this->m_minimumReadBackupSize);

		this->m_backupMaskKernel(
			data,
			this->GetBackupAddressFromIndex(firstElementIndex),
			reinterpret_cast<uint8_t*>(&this->m_records[firstElementIndex]),
			numElements,
			lsbMask,
			packedSizes);
	}

	void ApproximateBufferArrayRecord::PrepareLSBDropOverlapRange(
		const size_t firstElementIndex,
		const size_t numElements,
		uint8_t* const __restrict__ data,
		const size_t dataSize,
		const uint8_t lsbMask) noexcept
	{
		static_assert(sizeof(InjectionRecord) == 1, "Bulk record checks assume 1-byte InjectionRecord");
		static_assert(ErrorStatus::None == 0, "Zero-record fast path assumes ErrorStatus::None == 0");

		auto* const records = reinterpret_cast<uint8_t*>(&this->m_records[firstElementIndex]);
		constexpr uint8_t kLSBDropByte = static_cast<uint8_t>(ErrorStatus::LSBDrop);

		if (numElements == 32) {
			#if defined(__AVX2__)
				const __m256i rec32  = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(records));
				const __m256i drop32 = _mm256_set1_epi8(static_cast<char>(kLSBDropByte));
				if (__builtin_expect(_mm256_movemask_epi8(_mm256_cmpeq_epi8(rec32, drop32)) == -1, 1)) {
					return;
				}
				if (_mm256_testz_si256(rec32, rec32)) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
					return;
				}
			#elif defined(__SSE2__)
				const __m128i lo     = _mm_loadu_si128(reinterpret_cast<const __m128i*>(records));
				const __m128i hi     = _mm_loadu_si128(reinterpret_cast<const __m128i*>(records + 16));
				const __m128i drop16 = _mm_set1_epi8(static_cast<char>(kLSBDropByte));
				const __m128i eqAll  = _mm_and_si128(_mm_cmpeq_epi8(lo, drop16), _mm_cmpeq_epi8(hi, drop16));
				if (__builtin_expect(_mm_movemask_epi8(eqAll) == 0xFFFF, 1)) {
					return;
				}
				const __m128i orAll = _mm_or_si128(lo, hi);
				if (_mm_movemask_epi8(_mm_cmpeq_epi8(orAll, _mm_setzero_si128())) == 0xFFFF) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
					return;
				}
			#else
				uint64_t w0, w1, w2, w3;
				std::memcpy(&w0, records,      8);
				std::memcpy(&w1, records + 8,  8);
				std::memcpy(&w2, records + 16, 8);
				std::memcpy(&w3, records + 24, 8);
				constexpr uint64_t kAllDrop8 = static_cast<uint64_t>(kLSBDropByte) * 0x0101010101010101ULL;
				if (__builtin_expect(w0 == kAllDrop8 && w1 == kAllDrop8 && w2 == kAllDrop8 && w3 == kAllDrop8, 1)) {
					return;
				}
				if ((w0 | w1 | w2 | w3) == 0) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
					return;
				}
			#endif
		} else if (numElements == 16) {
			#if defined(__SSE2__)
				const __m128i rec16  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(records));
				const __m128i drop16 = _mm_set1_epi8(static_cast<char>(kLSBDropByte));
				if (__builtin_expect(_mm_movemask_epi8(_mm_cmpeq_epi8(rec16, drop16)) == 0xFFFF, 1)) {
					return;
				}
				if (_mm_movemask_epi8(_mm_cmpeq_epi8(rec16, _mm_setzero_si128())) == 0xFFFF) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
					return;
				}
			#else
				uint64_t w0, w1;
				std::memcpy(&w0, records,     8);
				std::memcpy(&w1, records + 8, 8);
				constexpr uint64_t kAllDrop8 = static_cast<uint64_t>(kLSBDropByte) * 0x0101010101010101ULL;
				if (__builtin_expect(w0 == kAllDrop8 && w1 == kAllDrop8, 1)) {
					return;
				}
				if ((w0 | w1) == 0) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
					return;
				}
			#endif
		} else if (numElements == 8) {
			uint64_t rec8;
			std::memcpy(&rec8, records, sizeof(rec8));
			constexpr uint64_t kAllDrop8 = static_cast<uint64_t>(kLSBDropByte) * 0x0101010101010101ULL;
			if (__builtin_expect(rec8 == kAllDrop8, 1)) {
				return;
			}
			if (rec8 == 0) {
				this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
				return;
			}
		} else if (numElements == 4) {
			uint32_t rec4;
			std::memcpy(&rec4, records, sizeof(rec4));
			constexpr uint32_t kAllDrop4 = static_cast<uint32_t>(kLSBDropByte) * 0x01010101u;
			if (__builtin_expect(rec4 == kAllDrop4, 1)) {
				return;
			}
			if (rec4 == 0) {
				this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, data, dataSize, lsbMask);
				return;
			}
		}

		this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
		this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, firstElementIndex + numElements);

		uint8_t* const backups = this->GetBackupAddressFromIndex(firstElementIndex);
		const size_t minBackup = this->m_minimumReadBackupSize;

		size_t runStart = 0;
		size_t runLen   = 0;

		for (size_t i = 0; i < numElements; ++i) {
			const uint8_t status = records[i];
			if (__builtin_expect(status == kLSBDropByte, 1)) {
				if (runLen != 0) {
					this->RecordDirtySpan(firstElementIndex + runStart, runLen);
					runLen = 0;
				}
				continue;
			}

			uint8_t* const elemPtr   = data + i * dataSize;
			uint8_t* const backupPtr = backups + i * minBackup;

			if (status == ErrorStatus::None) {
				HalfOpenRange::CopySmall(elemPtr, minBackup, backupPtr);
				elemPtr[0] &= lsbMask;
				records[i]  = kLSBDropByte;
				if (runLen == 0) {
					runStart = i;
				}
				++runLen;
			} else {
				// ErrorStatus::Read: restore clean backup, re-apply LSB mask, and revert status to LSBDrop
				if (runLen != 0) {
					this->RecordDirtySpan(firstElementIndex + runStart, runLen);
					runLen = 0;
				}
				HalfOpenRange::CopySmall(backupPtr, minBackup, elemPtr);
				elemPtr[0] &= lsbMask;
				records[i]  = kLSBDropByte;
			}
		}

		if (runLen != 0) {
			this->RecordDirtySpan(firstElementIndex + runStart, runLen);
		}
	}
#endif

void ApproximateBufferArrayRecord::FlushPendingWritesInRange(
	const size_t rangeStart,
	const size_t rangeEnd,
	const ADDRINT rangeBaseAddr,
	const size_t dataSize)
{
	if (rangeStart >= rangeEnd) {
		return;
	}

	auto* const records = this->m_records.get();
	#if LOG_FAULTS
		auto* const writeErrByBit = this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Write);
	#endif

	size_t pendingStart = 0;
	size_t pendingLen   = 0;

	auto flushWriteRun = [&]() {
		if (pendingLen != 0) {
			this->m_faultInjector.InjectFaultBatch<ErrorCategory::Write>(
				reinterpret_cast<uint8_t*>(rangeBaseAddr + (pendingStart - rangeStart) * dataSize),
				pendingLen,
				dataSize,
				nullptr
				IF_COMMA_LOGGING_FAULTS(writeErrByBit));
			pendingLen = 0;
		}
	};

	auto appendWriteRun = [&](const size_t runStart, const size_t runLen) {
		if (pendingLen == 0) {
			pendingStart = runStart;
			pendingLen   = runLen;
		} else if (runStart == pendingStart + pendingLen) {
			pendingLen += runLen;
		} else {
			flushWriteRun();
			pendingStart = runStart;
			pendingLen   = runLen;
		}
	};

	if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
		size_t i = rangeStart;

		#if defined(__AVX2__)
		const __m256i zero32  = _mm256_setzero_si256();
		const __m256i write32 = _mm256_set1_epi8(static_cast<char>(ErrorStatus::Write));
		for (; i + 32 <= rangeEnd; i += 32) {
			const __m256i chunk   = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&records[i]));
			const __m256i isWrite = _mm256_cmpeq_epi8(chunk, write32);
			const uint32_t wmask  = static_cast<uint32_t>(_mm256_movemask_epi8(isWrite));
			if (wmask == 0) {
				continue;
			}
			if (__builtin_expect(wmask == 0xFFFFFFFFu, 1)) {
				_mm256_storeu_si256(reinterpret_cast<__m256i*>(&records[i]), zero32);
				appendWriteRun(i, 32);
				continue;
			}
			// Clear ONLY Write bytes; preserve None, Read, and LSBDrop untouched
			_mm256_storeu_si256(
				reinterpret_cast<__m256i*>(&records[i]),
				_mm256_andnot_si256(isWrite, chunk));
			uint32_t w = wmask;
			while (w != 0) {
				const unsigned startBit = static_cast<unsigned>(__builtin_ctz(w));
				const uint64_t shifted  = static_cast<uint64_t>(w) >> startBit;
				const unsigned runLen   = static_cast<unsigned>(__builtin_ctzll(~shifted));
				w &= ~static_cast<uint32_t>(((uint64_t{1} << runLen) - 1) << startBit);
				appendWriteRun(i + startBit, runLen);
			}
		}
		#endif

		#if defined(__SSE2__)
		const __m128i zero16  = _mm_setzero_si128();
		const __m128i write16 = _mm_set1_epi8(static_cast<char>(ErrorStatus::Write));
		for (; i + 16 <= rangeEnd; i += 16) {
			const __m128i chunk   = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&records[i]));
			const __m128i isWrite = _mm_cmpeq_epi8(chunk, write16);
			const uint32_t wmask  = static_cast<uint32_t>(_mm_movemask_epi8(isWrite));
			if (wmask == 0) {
				continue;
			}
			if (__builtin_expect(wmask == 0xFFFFu, 1)) {
				_mm_storeu_si128(reinterpret_cast<__m128i*>(&records[i]), zero16);
				appendWriteRun(i, 16);
				continue;
			}
			_mm_storeu_si128(
				reinterpret_cast<__m128i*>(&records[i]),
				_mm_andnot_si128(isWrite, chunk));
			uint32_t w = wmask;
			while (w != 0) {
				const unsigned startBit = static_cast<unsigned>(__builtin_ctz(w));
				const uint64_t shifted  = static_cast<uint64_t>(w) >> startBit;
				const unsigned runLen   = static_cast<unsigned>(__builtin_ctzll(~shifted));
				w &= ~static_cast<uint32_t>(((uint64_t{1} << runLen) - 1) << startBit);
				appendWriteRun(i + startBit, runLen);
			}
		}
		#endif

		constexpr uint64_t kAllWrite8 = static_cast<uint64_t>(ErrorStatus::Write) * 0x0101010101010101ULL;
		for (; i + 8 <= rangeEnd; i += 8) {
			uint64_t word;
			std::memcpy(&word, &records[i], sizeof(word));
			if (word == 0) {
				continue;
			}
			if (__builtin_expect(word == kAllWrite8, 1)) {
				const uint64_t zero8 = 0;
				std::memcpy(reinterpret_cast<uint8_t*>(&records[i]), &zero8, sizeof(zero8));
				appendWriteRun(i, 8);
				continue;
			}
			for (size_t k = 0; k < 8; ++k) {
				if (records[i + k].errorStatus == ErrorStatus::Write) {
					records[i + k].errorStatus = ErrorStatus::None;
					appendWriteRun(i + k, 1);
				}
			}
		}

		for (; i < rangeEnd; ++i) {
			if (records[i].errorStatus == ErrorStatus::Write) {
				records[i].errorStatus = ErrorStatus::None;
				appendWriteRun(i, 1);
			}
		}
	} else {
		for (size_t i = rangeStart; i < rangeEnd; ++i) {
			if (records[i].errorStatus == ErrorStatus::Write) {
				records[i].errorStatus = ErrorStatus::None;
				appendWriteRun(i, 1);
			}
		}
	}

	flushWriteRun();
}

void ApproximateBufferArrayRecord::ClearReadFaultsInRange(
	const size_t rangeStart,
	const size_t rangeEnd,
	const ADDRINT rangeBaseAddr,
	const size_t dataSize)
{
	if (rangeStart >= rangeEnd) {
		return;
	}

	auto* const records = this->m_records.get();
	if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
		size_t idx = rangeStart;
		for (; idx + 8 <= rangeEnd; idx += 8) {
			uint64_t word;
			std::memcpy(&word, &records[idx], sizeof(word));
			if (__builtin_expect(word != 0, 0)) {
				for (size_t k = 0; k < 8; ++k) {
					if (records[idx + k].errorStatus != ErrorStatus::None) {
						this->ReverseFaultyRead(idx + k, rangeBaseAddr + (idx + k - rangeStart) * dataSize);
						records[idx + k].errorStatus = ErrorStatus::None;
					}
				}
			}
		}
		for (; idx < rangeEnd; ++idx) {
			if (__builtin_expect(records[idx].errorStatus != ErrorStatus::None, 0)) {
				this->ReverseFaultyRead(idx, rangeBaseAddr + (idx - rangeStart) * dataSize);
				records[idx].errorStatus = ErrorStatus::None;
			}
		}
	} else {
		ADDRINT currentAddress = rangeBaseAddr;
		for (size_t idx = rangeStart; idx < rangeEnd; ++idx, currentAddress += dataSize) {
			if (__builtin_expect(records[idx].errorStatus != ErrorStatus::None, 0)) {
				this->ReverseFaultyRead(idx, currentAddress);
				records[idx].errorStatus = ErrorStatus::None;
			}
		}
	}
}