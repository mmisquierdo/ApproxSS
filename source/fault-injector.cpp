#include "fault-injector.h"


std::array<std::default_random_engine, FaultInjector::genSize> FaultInjector::generator;
std::uniform_real_distribution<double> FaultInjector::occurrenceDistribution{0.0f, 1.0f};

FaultInjector::FaultInjector(const InjectionConfigurationReference& injectorCfg) : InjectionConfigurationLocal(injectorCfg) {}

#if !MULTIPLE_BER_ELEMENT
	IF_LSBDROPPED_ELSE(bool, void) FaultInjector::InjectFault(uint8_t* const __restrict__ data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;
		bool isFaultInjected = false;

		#if LSB_DROPPING
			bool isRandomFaultInjected = false;

			if (this->HasLSBDropping()) {
				if (toBackup) {
					toBackup->BackupReadData(data, true);
					isFaultInjected = true;
				}

				data[0] = data[0] & (FaultInjector::bitDroppingMask << this->GetLSBDropped()); //always sets first bit to zero, cant rely on toBackup because of write-faults
			}

			if (!FaultInjector::HasActiveBER(ber)) {
				return this->HasLSBDropping();
			}

			const size_t countStart = this->GetLSBDropped();;
		#else
			constexpr size_t countStart = 0;
		#endif
		
		for (size_t bitCount = countStart; bitCount < this->GetBitDepth(); ++bitCount) {
			const double randomProbability = FaultInjector::occurrenceDistribution(FaultInjector::generator[bitCount % FaultInjector::genSize]);

			if (randomProbability < ber) {
				if (toBackup && !isFaultInjected) {
					toBackup->BackupReadData(data); //isLSBDrop = false
					isFaultInjected = true;
					#if LSB_DROPPING
						isRandomFaultInjected = true;
					#endif
				}

				const uint8_t faultMask = FaultInjector::bitMask << (bitCount % BYTE_SIZE);
				data[bitCount/BYTE_SIZE] ^= faultMask;

				#if LOG_FAULTS
					++injectedByBit[bitCount];
				#endif
			}
		}

		#if LSB_DROPPING
			return isRandomFaultInjected;
		#endif
	}
#else
	IF_LSBDROPPED_ELSE(bool, void) FaultInjector::InjectFault(uint8_t* const __restrict__ data, double const * const ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;
		bool isFaultInjected = false;

		#if LSB_DROPPING
			bool isRandomFaultInjected = false;

			if (this->HasLSBDropping()) {
				if (toBackup) {
					toBackup->BackupReadData(data, true);
					isFaultInjected = true;
				}

				data[0] = data[0] & (FaultInjector::bitDroppingMask << this->GetLSBDropped()); //always sets first bit to zero
			}

			if (!FaultInjector::HasActiveBER(ber)) {
				return this->HasLSBDropping();
			}

			const size_t countStart = this->GetLSBDropped();;
		#else
			constexpr size_t countStart = 0;
		#endif
		
		for (size_t bitCount = countStart; bitCount < this->GetBitDepth(); ++bitCount) {
			const double randomProbability = FaultInjector::occurrenceDistribution(FaultInjector::generator[bitCount % FaultInjector::genSize]);

			if (randomProbability < ber[bitCount]) {
				if (toBackup && !isFaultInjected) {
					toBackup->BackupReadData(data); //isLSBDrop = false
					isFaultInjected = true;
				}
				#if LSB_DROPPING
					isRandomFaultInjected = true;
				#endif

				const uint8_t faultMask = FaultInjector::bitMask << (bitCount % BYTE_SIZE);
				data[bitCount/BYTE_SIZE] ^= faultMask;

				#if LOG_FAULTS
					++injectedByBit[bitCount];
				#endif
			}
		}

		#if LSB_DROPPING
			return isRandomFaultInjected;
		#endif
	}
#endif

#if OVERCHARGE_FLIP_BACK
	void FaultInjector::InjectFaultOvercharged(uint8_t* const __restrict__ data, double ber IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;

		#if LOG_FAULTS
			const uint64_t times = static_cast<uint64_t>(std::floor(ber));
			for (size_t i = 0; i < this->GetBitDepth(); ++i) {
				injectedByBit[i] += times;
			}
		#endif

		ber = std::fmod(ber, 2);

		if (ber >= 1) {			
			for (ssize_t toFlip = static_cast<ssize_t>(this->GetBitDepth()); toFlip > 0; toFlip -= BYTE_SIZE) {
				const uint8_t faultMask = static_cast<uint8_t>((0x01 << (static_cast<size_t>(toFlip) % BYTE_SIZE)) - 1);
				const size_t index = (this->GetBitDepth() - static_cast<size_t>(toFlip)) / BYTE_SIZE;

				data[index] ^= faultMask;
			}			
			
			ber -= 1;

			if (ber == 0) {
				return;
			}
		}

		this->InjectFault(data, ber, nullptr IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
#endif


GranularFaultInjector::GranularFaultInjector(const InjectionConfigurationReference& injectorCfg) : FaultInjector(injectorCfg) {
	this->m_instanceDistribution = std::uniform_int_distribution<size_t>(0, this->GetBitDepth() - 1);
}

void GranularFaultInjector::InjectFault(uint8_t* const data, const double ber, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
	++g_injectionCalls;	
	const double randomProbability = occurrenceDistribution(FaultInjector::generator[0]);

	if (randomProbability < (ber * static_cast<double>(this->GetBitDepth()))) {
		const size_t instanceIndex = this->m_instanceDistribution(FaultInjector::generator[0]);
		const uint8_t faultMask = FaultInjector::bitMask << (instanceIndex % BYTE_SIZE);

		if (toBackup) {
			toBackup->BackupReadData(data);
		}

		data[instanceIndex/BYTE_SIZE] ^= faultMask;

		#if LOG_FAULTS
			++injectedByBit[instanceIndex];
		#endif
	}
}

#if OVERCHARGE_FLIP_BACK
	void GranularFaultInjector::InjectFaultOvercharged(uint8_t* const __restrict__ data, double ber IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;

		for (/**/; ber * static_cast<double>(this->GetBitDepth()) > 1; --ber) {
			const size_t instanceIndex = m_instanceDistribution(FaultInjector::generator[0]);
			const uint8_t faultMask = FaultInjector::bitMask << (instanceIndex % BYTE_SIZE);

			data[instanceIndex/BYTE_SIZE] ^= faultMask;

			#if LOG_FAULTS
				++injectedByBit[instanceIndex];
			#endif
		}

		this->InjectFault(data, ber, nullptr IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
#endif


#if DISTANCE_BASED_FAULT_INJECTOR
	DistanceBasedInjectorRecord::DistanceBasedInjectorRecord(){}

	DistanceBasedInjectorRecord::DistanceBasedInjectorRecord(const std::pair<double, double>& meanAndDev, const size_t dataSizeInBytes, const size_t bitDepth) : m_errorDistanceDistribution(meanAndDev.first, meanAndDev.second) {
		if (!InjectionConfigurationBase::HasActiveBER(meanAndDev)) {
			this->m_nextErrorDistance = std::numeric_limits<int64_t>::max();
		} else {
			this->m_nextErrorDistance = 0;
			this->UpdateErrorDistanceAndInjectionBit(dataSizeInBytes, bitDepth);
		}
	}

	int64_t DistanceBasedInjectorRecord::GenerateNewNextErrorDistance() {
		return static_cast<int64_t>(std::abs(this->m_errorDistanceDistribution(FaultInjector::generator[0])));
	}

	bool DistanceBasedInjectorRecord::IsEnabled() const {
		return this->m_nextErrorDistance != std::numeric_limits<int64_t>::max();
	}

	void DistanceBasedInjectorRecord::UpdateErrorDistanceAndInjectionBit(const size_t dataSizeInBytes, const size_t bitDepth) {
		const int64_t nextErrorDistanceInBits = ((this->m_nextErrorDistance/static_cast<int64_t>(dataSizeInBytes)) * static_cast<int64_t>(bitDepth)) + this->GenerateNewNextErrorDistance();
		
		this->m_nextErrorDistance = (nextErrorDistanceInBits/static_cast<int64_t>(bitDepth)) * static_cast<int64_t>(dataSizeInBytes);
		this->m_injectionBit = static_cast<size_t>(std::abs(nextErrorDistanceInBits % static_cast<int64_t>(bitDepth)));
	}

	DistanceBasedFaultInjector::DistanceBasedFaultInjector(const InjectionConfigurationReference& injectorCfg, const size_t dataSizeInBytes) : FaultInjector(injectorCfg) , m_dataSizeInBytes(dataSizeInBytes) {
		#if MULTIPLE_BER_CONFIGURATION
			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				//this->m_recordArray[i] = std::unique_ptr<DistanceBasedInjectorRecord[]>((DistanceBasedInjectorRecord*) std::malloc(sizeof(DistanceBasedInjectorRecord) * injectorCfg.GetBerCount(i))); // "not supported" by Pin 4.0
				this->m_recordArray[i] = std::unique_ptr<DistanceBasedInjectorRecord[]>(new DistanceBasedInjectorRecord[injectorCfg.GetBerCount(i)]);

				for (size_t j = 0; j < injectorCfg.GetBerCount(i); ++j) {
					this->m_recordArray[i][j] = DistanceBasedInjectorRecord(injectorCfg.GetBer(i, j), this->m_dataSizeInBytes, this->GetBitDepth());
				}
			}

			this->ReviseRecords();
		#else
			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				this->m_record[i] = DistanceBasedInjectorRecord(injectorCfg.GetBer(i), this->m_dataSizeInBytes, this->GetBitDepth());
			}
		#endif
	};

	#if MULTIPLE_BER_CONFIGURATION
		void DistanceBasedFaultInjector::AdvanceBerIndex() {
			this->ReviseRecords();
		}

		void DistanceBasedFaultInjector::ResetBerIndex(const uint64_t newCreationPeriod) {
			InjectionConfigurationLocal::ResetBerIndex(newCreationPeriod);
			this->ReviseRecords();
		}

		void DistanceBasedFaultInjector::ReviseRecord(const size_t errorCat) {
			this->m_record[errorCat] = this->GetInjectorRecord(errorCat, this->GetBerCurrentIndex(errorCat));
		}

		void DistanceBasedFaultInjector::ReviseRecords() {
			for (size_t i = 0; i < ErrorCategory::Size; ++i) {
				this->ReviseRecord(i);
			}
		}

		DistanceBasedInjectorRecord* DistanceBasedFaultInjector::GetInjectorRecord(const size_t errorCat, const size_t index) {
			return &(this->m_recordArray[errorCat][index % this->GetBerCount(errorCat)]);
		}

		void DistanceBasedFaultInjector::InjectFault(uint8_t* data, const size_t errorCat, const size_t recordIndex, const ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
			DistanceBasedInjectorRecord& record = *(this->GetInjectorRecord(errorCat, recordIndex));

			/*if (!record.IsEnabled()) {
				return;
			}*/

			this->InjectFault(data, record, accessSizeInBytes, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
		}
	#endif

	DistanceBasedInjectorRecord* DistanceBasedFaultInjector::GetInjectorRecord(const size_t errorCat) {
		#if MULTIPLE_BER_CONFIGURATION
			return this->m_record[errorCat];
		#else
			return &this->m_record[errorCat];
		#endif
	}

	void DistanceBasedFaultInjector::InjectFault(uint8_t* data, DistanceBasedInjectorRecord& injectorRecord, ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		++g_injectionCalls;
		const uint8_t* lastBackedupReadData = nullptr; 

		int64_t& errorDistance = injectorRecord.m_nextErrorDistance;

		errorDistance -= accessSizeInBytes;

		while (errorDistance < 0) {
			data += (accessSizeInBytes + errorDistance);

			if (toBackup && data != lastBackedupReadData) {
				toBackup->BackupReadData(data);
				lastBackedupReadData = data;
			}

			const size_t injectionBit = injectorRecord.m_injectionBit;

			data[injectionBit/BYTE_SIZE] ^= (FaultInjector::bitMask << (injectionBit % BYTE_SIZE));

			#if LOG_FAULTS
				++injectedByBit[injectionBit];
			#endif

			accessSizeInBytes = -errorDistance;
			injectorRecord.UpdateErrorDistanceAndInjectionBit(this->m_dataSizeInBytes, this->GetBitDepth());
		}
	}

	void DistanceBasedFaultInjector::InjectFault(uint8_t* data, const size_t errorCat, const ssize_t accessSizeInBytes, ApproximateBuffer* const toBackup IF_COMMA_LOGGING_FAULTS(uint64_t* const injectedByBit)) {
		DistanceBasedInjectorRecord& record = *(this->GetInjectorRecord(errorCat));

		/*if (!record.IsEnabled()) {
			return;
		}*/

		this->InjectFault(data, record, accessSizeInBytes, toBackup IF_COMMA_LOGGING_FAULTS(injectedByBit));
	}
#endif