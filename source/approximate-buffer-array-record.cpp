/* ==================================================================== */
/* Long Term Approximate Buffer											*/
/* ==================================================================== */

#include "approximate-buffer-array-record.h"

#include "target-instrumentation.h"

namespace BorrowedMemory {
	//if LONG_TERM_BUFFER
		InjectionRecordPool g_injectionRecords;
		ReadBackupsPool g_readBackups;

		#if LOG_FAULTS
			WriteSupportRecordPool g_writeSupportRecordPool;
		#endif
	//#endif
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
    this->m_lowestInjectedElement  = this->GetIndexFromAddress(this->m_finalAddress);
    this->m_highestInjectedElement = this->GetIndexFromAddress(this->m_initialAddress);
    this->m_dirtySpans.clear();
    this->m_dirtyListOverflow = false;
    this->m_hasDirtyWrites    = false;

    this->m_records = BorrowedMemory::g_injectionRecords.Acquire(this->GetNumberOfElements(), this->m_recordsCapacity);
    this->m_readBackups = BorrowedMemory::g_readBackups.Acquire(this->GetTotalNecessaryReadBackupSize(), this->m_readBackupsCapacity);

	#if LOG_FAULTS
        this->m_writeSupportRecords = BorrowedMemory::g_writeSupportRecordPool.Acquire(this->GetNumberOfElements(), this->m_writeSupportRecordsCapacity);
    #endif
}

//MUST LOCK
void ApproximateBufferArrayRecord::GiveAwayRecordsAndBackups(const bool giveAwayRecords) {
    ApproximateBuffer::GiveAwayRecordsAndBackups(giveAwayRecords);

    if (giveAwayRecords) {
        BorrowedMemory::g_injectionRecords.Release(std::move(this->m_records), this->m_recordsCapacity);
        BorrowedMemory::g_readBackups.Release(std::move(this->m_readBackups), this->m_readBackupsCapacity);

        #if LOG_FAULTS
            BorrowedMemory::g_writeSupportRecordPool.Release(std::move(this->m_writeSupportRecords), this->m_writeSupportRecordsCapacity);
        #endif
    } else {
        this->m_records.reset();
        this->m_readBackups.reset();

        #if LOG_FAULTS
            this->m_writeSupportRecords.reset();
        #endif
    }

    this->m_recordsCapacity     = 0;
    this->m_readBackupsCapacity = 0;

    #if LOG_FAULTS
        this->m_writeSupportRecordsCapacity = 0;
    #endif
}

//WAS LOCKED
bool ApproximateBufferArrayRecord::RetireBuffer(const bool giveAwayRecords) {
	if (this->m_isActive >= 1) { // if there's at least one thread using it...
		this->m_isActive--;

		if (this->m_isActive == 0) { // failsafe against repeated retirements
			const size_t lowest     = this->m_lowestInjectedElement;
			const size_t highestEnd = this->m_highestInjectedElement;

			if (lowest < highestEnd) {
				auto* const records    = this->m_records.get();
				const size_t dataSize  = this->m_dataSizeInBytes;
				const ADDRINT baseAddr = this->initial();

				if (__builtin_expect(!this->m_dirtyListOverflow && !this->m_hasDirtyWrites, 1)) {
					const size_t minBackup = this->m_minimumReadBackupSize;
					uint8_t* const backups = this->m_readBackups.get();
					auto* const recBytes   = reinterpret_cast<uint8_t*>(records);

					if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
						if (__builtin_expect(dataSize == 2 && minBackup == 1, 1)) {
							#if defined(__AVX2__)
								const __m128i zero128   = _mm_setzero_si128();
								const __m256i hiMask256 = _mm256_set1_epi16(static_cast<int16_t>(0xFF00u));
							#endif
							#if defined(__SSE2__)
								const __m128i zero128s  = _mm_setzero_si128();
								const __m128i hiMask128 = _mm_set1_epi16(static_cast<int16_t>(0xFF00u));
							#endif

							for (const DirtySpan& span : this->m_dirtySpans) {
								size_t i         = span.start;
								const size_t end = i + span.len;

								if (span.len == 1) {
									if (recBytes[i] != ErrorStatus::None) {
										*reinterpret_cast<uint8_t*>(baseAddr + i * 2) = backups[i];
										recBytes[i] = ErrorStatus::None;
									}
									continue;
								}

								#if defined(__AVX2__)
									for (; i + 16 <= end; i += 16) {
										const __m128i r16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(recBytes + i));
										const int zmask   = _mm_movemask_epi8(_mm_cmpeq_epi8(r16, zero128));
										if (__builtin_expect(zmask == 0, 1)) {
											const __m128i b16  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(backups + i));
											const __m256i cur  = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(baseAddr + i * 2));
											const __m256i rest = _mm256_or_si256(_mm256_and_si256(cur, hiMask256), _mm256_cvtepu8_epi16(b16));
											_mm256_storeu_si256(reinterpret_cast<__m256i*>(baseAddr + i * 2), rest);
											_mm_storeu_si128(reinterpret_cast<__m128i*>(recBytes + i), zero128);
										} else if (zmask != 0xFFFF) {
											uint32_t nz = static_cast<uint32_t>(zmask) ^ 0xFFFFu;
											while (nz != 0) {
												const size_t idx = i + static_cast<unsigned>(__builtin_ctz(nz));
												*reinterpret_cast<uint8_t*>(baseAddr + idx * 2) = backups[idx];
												recBytes[idx] = ErrorStatus::None;
												nz &= (nz - 1);
											}
										}
									}
								#endif
								#if defined(__SSE2__)
									for (; i + 8 <= end; i += 8) {
										const __m128i r8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(recBytes + i));
										const int zmask  = _mm_movemask_epi8(_mm_cmpeq_epi8(r8, zero128s)) & 0xFF;
										if (__builtin_expect(zmask == 0, 1)) {
											const __m128i b8   = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(backups + i));
											const __m128i cur  = _mm_loadu_si128(reinterpret_cast<const __m128i*>(baseAddr + i * 2));
											const __m128i rest = _mm_or_si128(_mm_and_si128(cur, hiMask128), _mm_unpacklo_epi8(b8, zero128s));
											_mm_storeu_si128(reinterpret_cast<__m128i*>(baseAddr + i * 2), rest);
											uint64_t z8 = 0;
											std::memcpy(recBytes + i, &z8, sizeof(z8));
										} else if (zmask != 0xFF) {
											uint32_t nz = static_cast<uint32_t>(zmask) ^ 0xFFu;
											while (nz != 0) {
												const size_t idx = i + static_cast<unsigned>(__builtin_ctz(nz));
												*reinterpret_cast<uint8_t*>(baseAddr + idx * 2) = backups[idx];
												recBytes[idx] = ErrorStatus::None;
												nz &= (nz - 1);
											}
										}
									}
								#endif
								for (; i < end; ++i) {
									if (recBytes[i] != ErrorStatus::None) {
										*reinterpret_cast<uint8_t*>(baseAddr + i * 2) = backups[i];
										recBytes[i] = ErrorStatus::None;
									}
								}
							}
						} else if (dataSize == minBackup && (dataSize == 1 || dataSize == 2)) {
							const size_t shift = (dataSize == 2) ? 1 : 0;
							#if defined(__SSE2__)
								const __m128i zero128 = _mm_setzero_si128();
							#endif

							for (const DirtySpan& span : this->m_dirtySpans) {
								size_t i         = span.start;
								const size_t end = i + span.len;

								if (span.len == 1) {
									if (recBytes[i] != ErrorStatus::None) {
										HalfOpenRange::CopySmall(backups + (i << shift), dataSize, reinterpret_cast<uint8_t*>(baseAddr + (i << shift)));
										recBytes[i] = ErrorStatus::None;
									}
									continue;
								}

								#if defined(__SSE2__)
									for (; i + 16 <= end; i += 16) {
										const __m128i r16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(recBytes + i));
										const int zmask   = _mm_movemask_epi8(_mm_cmpeq_epi8(r16, zero128));
										if (__builtin_expect(zmask == 0, 1)) {
											std::memcpy(reinterpret_cast<uint8_t*>(baseAddr + (i << shift)), backups + (i << shift), 16u << shift);
											_mm_storeu_si128(reinterpret_cast<__m128i*>(recBytes + i), zero128);
										} else if (zmask != 0xFFFF) {
											uint32_t nz = static_cast<uint32_t>(zmask) ^ 0xFFFFu;
											while (nz != 0) {
												const size_t idx = i + static_cast<unsigned>(__builtin_ctz(nz));
												HalfOpenRange::CopySmall(backups + (idx << shift), dataSize, reinterpret_cast<uint8_t*>(baseAddr + (idx << shift)));
												recBytes[idx] = ErrorStatus::None;
												nz &= (nz - 1);
											}
										}
									}
								#endif
								for (; i < end; ++i) {
									if (recBytes[i] != ErrorStatus::None) {
										HalfOpenRange::CopySmall(backups + (i << shift), dataSize, reinterpret_cast<uint8_t*>(baseAddr + (i << shift)));
										recBytes[i] = ErrorStatus::None;
									}
								}
							}
						} else {
							for (const DirtySpan& span : this->m_dirtySpans) {
								const size_t end = static_cast<size_t>(span.start) + span.len;
								for (size_t i = span.start; i < end; ++i) {
									if (records[i].errorStatus != ErrorStatus::None) {
										this->ProcessReadMemoryElement(records, i, baseAddr + i * dataSize IF_COMMA_LSBDROPPED(true));
									}
								}
							}
						}
					} else {
						for (const DirtySpan& span : this->m_dirtySpans) {
							const size_t end = static_cast<size_t>(span.start) + span.len;
							for (size_t i = span.start; i < end; ++i) {
								if (records[i].errorStatus != ErrorStatus::None) {
									this->ProcessReadMemoryElement(records, i, baseAddr + i * dataSize IF_COMMA_LSBDROPPED(true));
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
									this->ProcessReadMemoryElement(records, elementIndex, baseAddr + elementIndex * dataSize IF_COMMA_LSBDROPPED(true));
								}
							}
						}
					#endif

						// Scalar tail for the remaining elements
						for (; i < highestEnd; ++i) {
							if (records[i].errorStatus != ErrorStatus::None) {
								this->ProcessReadMemoryElement(records, i, baseAddr + i * dataSize IF_COMMA_LSBDROPPED(true));
							}
						}
					} else {
						// Fallback when sizeof(InjectionRecord) != 1 (or ErrorStatus::None != 0)
						ADDRINT address = baseAddr + lowest * dataSize;
						for (size_t elementIndex = lowest; elementIndex < highestEnd; ++elementIndex, address += dataSize) {
							if (records[elementIndex].errorStatus != ErrorStatus::None) {
								this->ProcessReadMemoryElement(records, elementIndex, address IF_COMMA_LSBDROPPED(true));
							}
						}
					}
				}
			}

			this->m_dirtySpans.clear();
			this->m_dirtyListOverflow = false;
			this->m_hasDirtyWrites    = false;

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

//MUST LOCK
void ApproximateBufferArrayRecord::RecordFaultyWriteSupport(const size_t elementIndex) {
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
void ApproximateBufferArrayRecord::ApplyWriteFault(const size_t elementIndex, const ADDRINT accessedAddress) {
	this->m_faultInjector.InjectFault<ErrorCategory::Write>(
		reinterpret_cast<uint8_t*>(accessedAddress),
		nullptr
		IF_COMMA_LOGGING_FAULTS(this->m_writeSupportRecords[elementIndex].writeErrorsCountByBit));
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

	#if LOG_FAULTS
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

    return status;
}


void ApproximateBufferArrayRecord::InjectReadMemoryElement(const ADDRINT accessedAddress
	#if LSB_DROPPING
		, const uint8_t currentErrorStatus
		, const bool hasLSBDropping
	#endif
	IF_COMMA_LOGGING_FAULTS(ErrorCountsByBitType errorCountsByBit))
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
void ApproximateBufferArrayRecord::HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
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
	this->m_hasDirtyWrites = true;

    InjectionRecord* const records = this->m_records.get();
    for (size_t elementIndex = firstElementIndex; elementIndex < endElementIndex; ++elementIndex) {
        this->ProcessWrittenMemoryElement(records, elementIndex, ErrorStatus::Write, true);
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

void ApproximateBufferArrayRecord::HandleMemoryWriteSingleElementUnsafe(const ADDRINT accessedAddress, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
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
			this->ProcessWrittenMemoryElement(this->m_records.get(), elementIndex, ErrorStatus::None, false);
		}
		return;
	}

	const size_t elementIndex      = this->GetIndexFromAddress(accessedAddress);
	this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, elementIndex);
	this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, elementIndex + 1);
	this->m_hasDirtyWrites = true;
	this->ProcessWrittenMemoryElement(this->m_records.get(), elementIndex, ErrorStatus::Write, true);
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const* const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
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
	this->m_hasDirtyWrites = true;
}

//WAS LOCKED
void ApproximateBufferArrayRecord::HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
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

	auto resolveDirtyRange = [&](const size_t firstElementIndex, const size_t lowest, const size_t highestEnd) {
		const size_t loopStart = std::max(firstElementIndex, lowest);
		const size_t loopEnd   = std::min(firstElementIndex + numElements, highestEnd);
		if (loopStart >= loopEnd) {
			return;
		}

		auto* const records = this->m_records.get();
		if constexpr (sizeof(InjectionRecord) == 1 && ErrorStatus::None == 0) {
			size_t idx = loopStart;
			for (; idx + 8 <= loopEnd; idx += 8) {
				uint64_t word;
				std::memcpy(&word, &records[idx], sizeof(word));
				if (__builtin_expect(word != 0, 0)) {
					for (size_t k = 0; k < 8; ++k) {
						if (records[idx + k].errorStatus != ErrorStatus::None) {
							this->ProcessReadMemoryElement(
								records, idx + k,
								initialAddress + (idx + k - firstElementIndex) * dataSize);
						}
					}
				}
			}
			for (; idx < loopEnd; ++idx) {
				if (__builtin_expect(records[idx].errorStatus != ErrorStatus::None, 0)) {
					this->ProcessReadMemoryElement(
						records, idx,
						initialAddress + (idx - firstElementIndex) * dataSize);
				}
			}
		} else {
			ADDRINT currentAddress = initialAddress + (loopStart - firstElementIndex) * dataSize;
			for (size_t idx = loopStart; idx < loopEnd; ++idx, currentAddress += dataSize) {
				if (__builtin_expect(records[idx].errorStatus != ErrorStatus::None, 0)) {
					this->ProcessReadMemoryElement(records, idx, currentAddress);
				}
			}
		}
	};

	if (!shouldInject) {
		const size_t lowest     = this->m_lowestInjectedElement;
		const size_t highestEnd = this->m_highestInjectedElement;
		if (lowest < highestEnd) {
			resolveDirtyRange(indexer.GetIndex(initialAddress), lowest, highestEnd);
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
				!this->m_hasDirtyWrites &&
				indexer.isPowerOfTwoSize &&
				sizeof(InjectionRecord) == 1 &&
				(static_cast<size_t>(accessSize) == (numElements << indexer.dataSizeShift)) &&
				((initialAddress - this->m_initialAddress) == (firstElementIndex << indexer.dataSizeShift)) &&
				this->m_faultInjector.CanBatchAfterLSBDrop<ErrorCategory::Read>();

			if (__builtin_expect(canBatchLSB, 1)) {
				const uint8_t lsbMask   = this->m_faultInjector.GetLSBDropMask();
				uint8_t* const dataPtr  = reinterpret_cast<uint8_t*>(initialAddress);
				const size_t lowest     = this->m_lowestInjectedElement;
				const size_t highestEnd = this->m_highestInjectedElement;

				const bool overlapsDirty =
					(lowest < highestEnd) &&
					(firstElementIndex < highestEnd) &&
					((firstElementIndex + numElements) > lowest);

				if (__builtin_expect(!overlapsDirty, 1)) {
					this->BackupAndMaskLSBDropRange(firstElementIndex, numElements, dataPtr, dataSize, lsbMask);
				} else {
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

	const size_t lowest     = this->m_lowestInjectedElement;
	const size_t highestEnd = this->m_highestInjectedElement;

	if (lowest < highestEnd) {
		const size_t firstElementIndex = indexer.GetIndex(initialAddress);
		const bool overlapsDirty =
			(firstElementIndex < highestEnd) &&
			((firstElementIndex + numElements) > lowest);

		if (overlapsDirty) {
			if (__builtin_expect(!this->m_hasDirtyWrites && canUseBatch, 1)) {
				resolveDirtyRange(firstElementIndex, lowest, highestEnd);
			} else {
				// Exact interleaved path when write faults or LSB dropping are active
				const ADDRINT finalAddress = initialAddress + accessSize;
				const size_t dirtySpan     = highestEnd - lowest;
				auto* const records        = this->m_records.get();
				ADDRINT currentAddress     = initialAddress;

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
						currentAddress
						#if LSB_DROPPING
							, statusAfter, hasLSBDropping
						#endif
						IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
				}
				return;
			}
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
void ApproximateBufferArrayRecord::HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const* const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
	const UINT32 numElements = memOpInfo->NumOfElements();
	const bool shouldInject  = this->GetShouldInject(ErrorCategory::Read, isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(isBufferInThread));
	const size_t dataSize    = this->m_dataSizeInBytes;

	this->m_periodLog.IncreaseAccess(shouldInject IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, dataSize * numElements);

	const size_t lowest     = this->m_lowestInjectedElement;
	const size_t highestEnd = this->m_highestInjectedElement;
	const bool hasDirty     = lowest < highestEnd;

	if (!shouldInject && !hasDirty) {
		return;
	}

	// memOpInfo->NumOfElements() > 0 already checked
	if (!shouldInject) {
		auto* const records    = this->m_records.get();
		const auto indexer     = this->GetIndexingParams();
		const size_t dirtySpan = highestEnd - lowest;
		UINT32 i = 0;
		do {
			const ADDRINT addr = memOpInfo->ElementAddress(i);
			const size_t idx   = indexer.GetIndex(addr);
			if ((idx - lowest) < dirtySpan) {
				this->ProcessReadMemoryElement(records, idx, addr);
			}
		} while (++i < numElements);

		return;
	}

	#if LSB_DROPPING
		const bool hasLSBDropping = this->m_faultInjector.HasLSBDropping();
	#endif
	#if LOG_FAULTS
		decltype(auto) errorCountsByBit = this->m_periodLog.GetErrorCountsByBit(ErrorCategory::Read);
	#endif

	// Fast path: buffer is clean — skip Pass 1, records, indexer, and stack buffer
	if (!hasDirty) {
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

	// x86-64 AVX2/AVX-512 gathers have at most 16 lanes //TODO: check in the future
	constexpr UINT32 kMaxGatherLanes = 16;
	ADDRINT addrs[kMaxGatherLanes];
#if LSB_DROPPING
	uint8_t statuses[kMaxGatherLanes];
#endif

	auto* const records    = this->m_records.get();
	const auto indexer     = this->GetIndexingParams();
	const size_t dirtySpan = highestEnd - lowest;

	// Pass 1: process/revert all prior errors and cache lane addresses
	UINT32 i = 0;
	do {
		const ADDRINT addr = memOpInfo->ElementAddress(i);
		addrs[i]           = addr;
		const size_t idx   = indexer.GetIndex(addr);

		#if LSB_DROPPING
			uint8_t statusAfter = ErrorStatus::None;
		#endif
		if ((idx - lowest) < dirtySpan) {
			#if LSB_DROPPING
				statusAfter =
			#endif
				this->ProcessReadMemoryElement(records, idx, addr);
		}
		#if LSB_DROPPING
			statuses[i] = statusAfter;
		#endif
	} while (++i < numElements);

	// Pass 2: inject new read faults using cached addresses (no extra virtual calls)
	i = 0;
	do {
		this->InjectReadMemoryElement(
			addrs[i]
			#if LSB_DROPPING
				, statuses[i], hasLSBDropping
			#endif
			IF_COMMA_LOGGING_FAULTS(errorCountsByBit));
	} while (++i < numElements);
}

#if LSB_DROPPING
	void ApproximateBufferArrayRecord::BackupAndMaskLSBDropRange(
		const size_t firstElementIndex,
		const size_t numElements,
		uint8_t* const __restrict__ data,
		const size_t dataSize,
		const uint8_t lsbMask) noexcept
	{
		static_assert(sizeof(InjectionRecord) == 1, "Bulk record memset assumes 1-byte InjectionRecord");

		const size_t minBackup = this->m_minimumReadBackupSize;
		uint8_t* const __restrict__ backups = this->GetBackupAddressFromIndex(firstElementIndex);
		auto* const __restrict__ records    = reinterpret_cast<uint8_t*>(&this->m_records[firstElementIndex]);

		this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
		this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, firstElementIndex + numElements);
		this->RecordDirtySpan(firstElementIndex, numElements);

		if (__builtin_expect(dataSize == 2 && minBackup == 1, 1)) {
			size_t i = 0;
			#if defined(__AVX2__)
				const __m128i loByteMask128 = _mm_set1_epi16(0x00FF);
				const __m256i lsbMask256    = _mm256_set1_epi16(static_cast<int16_t>(0xFF00u | lsbMask));
				const __m128i rec16         = _mm_set1_epi8(static_cast<char>(ErrorStatus::LSBDrop));
				for (; i + 16 <= numElements; i += 16) {
					const __m256i v     = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i * 2));
					const __m128i lo128 = _mm256_castsi256_si128(v);
					const __m128i hi128 = _mm256_extracti128_si256(v, 1);
					const __m128i b16   = _mm_packus_epi16(
						_mm_and_si128(lo128, loByteMask128),
						_mm_and_si128(hi128, loByteMask128));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(backups + i), b16);
					_mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i * 2), _mm256_and_si256(v, lsbMask256));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(records + i), rec16);
				}
			#endif
			#if defined(__SSE2__)
				const __m128i loByteMask128s = _mm_set1_epi16(0x00FF);
				const __m128i lsbMask128     = _mm_set1_epi16(static_cast<int16_t>(0xFF00u | lsbMask));
				constexpr uint64_t rec8      = static_cast<uint64_t>(ErrorStatus::LSBDrop) * 0x0101010101010101ULL;
				for (; i + 8 <= numElements; i += 8) {
					const __m128i v      = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 2));
					const __m128i masked = _mm_and_si128(v, loByteMask128s);
					const __m128i b8     = _mm_packus_epi16(masked, masked);
					_mm_storel_epi64(reinterpret_cast<__m128i*>(backups + i), b8);
					_mm_storeu_si128(reinterpret_cast<__m128i*>(data + i * 2), _mm_and_si128(v, lsbMask128));
					std::memcpy(records + i, &rec8, sizeof(rec8));
				}
			#endif
			for (; i < numElements; ++i) {
				backups[i]   = data[i * 2];
				data[i * 2] &= lsbMask;
				records[i]   = ErrorStatus::LSBDrop;
			}
			return;
		}

		if (dataSize == 1 && minBackup == 1) {
			std::memcpy(backups, data, numElements);
			std::memset(records, ErrorStatus::LSBDrop, numElements);
			size_t i = 0;
			#if defined(__AVX2__)
				const __m256i m256 = _mm256_set1_epi8(static_cast<char>(lsbMask));
				for (; i + 32 <= numElements; i += 32) {
					const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i));
					_mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i), _mm256_and_si256(v, m256));
				}
			#endif
			#if defined(__SSE2__)
				const __m128i m128 = _mm_set1_epi8(static_cast<char>(lsbMask));
				for (; i + 16 <= numElements; i += 16) {
					const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(data + i), _mm_and_si128(v, m128));
				}
			#endif
			for (; i < numElements; ++i) {
				data[i] &= lsbMask;
			}
			return;
		}

		if (dataSize == 2 && minBackup == 2) {
			std::memcpy(backups, data, numElements * 2);
			std::memset(records, ErrorStatus::LSBDrop, numElements);
			size_t i = 0;
			#if defined(__AVX2__)
				const __m256i m256 = _mm256_set1_epi16(static_cast<int16_t>(0xFF00u | lsbMask));
				for (; i + 16 <= numElements; i += 16) {
					const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + i * 2));
					_mm256_storeu_si256(reinterpret_cast<__m256i*>(data + i * 2), _mm256_and_si256(v, m256));
				}
			#endif
			#if defined(__SSE2__)
				const __m128i m128 = _mm_set1_epi16(static_cast<int16_t>(0xFF00u | lsbMask));
				for (; i + 8 <= numElements; i += 8) {
					const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + i * 2));
					_mm_storeu_si128(reinterpret_cast<__m128i*>(data + i * 2), _mm_and_si128(v, m128));
				}
			#endif
			for (; i < numElements; ++i) {
				data[i * 2] &= lsbMask;
			}
			return;
		}

		// Generic fallback for any other (dataSize, minBackup)
		std::memset(records, ErrorStatus::LSBDrop, numElements);
		for (size_t i = 0; i < numElements; ++i) {
			uint8_t* const elemPtr = data + i * dataSize;
			HalfOpenRange::CopySmall(elemPtr, minBackup, backups + i * minBackup);
			elemPtr[0] &= lsbMask;
		}
	}

	void ApproximateBufferArrayRecord::PrepareLSBDropOverlapRange(
		const size_t firstElementIndex,
		const size_t numElements,
		uint8_t* const __restrict__ data,
		const size_t dataSize,
		const uint8_t lsbMask) noexcept
	{
		static_assert(sizeof(InjectionRecord) == 1, "Bulk record scan assumes 1-byte InjectionRecord");
		auto* const __restrict__ records = reinterpret_cast<uint8_t*>(&this->m_records[firstElementIndex]);

		// Fast path: check if every element in this SIMD read is already ErrorStatus::LSBDrop (0 work!)
		#if defined(__SSE2__)
			if (numElements == 16) {
				const __m128i rec = _mm_loadu_si128(reinterpret_cast<const __m128i*>(records));
				const __m128i eq  = _mm_cmpeq_epi8(rec, _mm_set1_epi8(static_cast<char>(ErrorStatus::LSBDrop)));
				if (__builtin_expect(_mm_movemask_epi8(eq) == 0xFFFF, 1)) {
					return;
				}
			} else if (numElements == 8) {
				uint64_t rec8;
				std::memcpy(&rec8, records, sizeof(rec8));
				constexpr uint64_t kAllDrop8 = static_cast<uint64_t>(ErrorStatus::LSBDrop) * 0x0101010101010101ULL;
				if (__builtin_expect(rec8 == kAllDrop8, 1)) {
					return;
				}
			}
		#endif
		#if defined(__AVX2__)
			if (numElements == 32) {
				const __m256i rec = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(records));
				const __m256i eq  = _mm256_cmpeq_epi8(rec, _mm256_set1_epi8(static_cast<char>(ErrorStatus::LSBDrop)));
				if (__builtin_expect(static_cast<uint32_t>(_mm256_movemask_epi8(eq)) == 0xFFFFFFFFu, 1)) {
					return;
				}
			}
		#endif

		// Mixed overlap (guaranteed !m_hasDirtyWrites -> only None, LSBDrop, or Read)
		const size_t minBackup = this->m_minimumReadBackupSize;
		uint8_t* const __restrict__ backups = this->GetBackupAddressFromIndex(firstElementIndex);
		bool sawNone = false;

		for (size_t i = 0; i < numElements; ++i) {
			const uint8_t st = records[i];
			if (__builtin_expect(st == ErrorStatus::LSBDrop, 1)) {
				continue;
			}
			uint8_t* const elemPtr   = data + i * dataSize;
			uint8_t* const backupPtr = backups + i * minBackup;
			if (st == ErrorStatus::Read) {
				// Revert prior BER flip, keep pristine backup, re-apply LSB drop
				if (minBackup == 1) {
					elemPtr[0] = backupPtr[0] & lsbMask;
				} else {
					HalfOpenRange::CopySmall(backupPtr, minBackup, elemPtr);
					elemPtr[0] &= lsbMask;
				}
				records[i] = ErrorStatus::LSBDrop;
			} else {
				// ErrorStatus::None: first-time touch in a partial overlap
				if (minBackup == 1) {
					backupPtr[0] = elemPtr[0];
				} else {
					HalfOpenRange::CopySmall(elemPtr, minBackup, backupPtr);
				}
				elemPtr[0] &= lsbMask;
				records[i]  = ErrorStatus::LSBDrop;
				sawNone     = true;
			}
		}

		if (sawNone) {
			this->m_lowestInjectedElement  = std::min(this->m_lowestInjectedElement, firstElementIndex);
			this->m_highestInjectedElement = std::max(this->m_highestInjectedElement, firstElementIndex + numElements);
			this->RecordDirtySpan(firstElementIndex, numElements);
		}
	}
#endif