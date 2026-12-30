//MUST LOCK
#include "tracking-buffer.h"

template <bool isPrecise>
TrackingBuffer<isPrecise>::TrackingBuffer(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes, const size_t bitDepth, const int64_t configurationId) :
	BufferInterface(start_address, end_address, dataSizeInBytes, isPrecise),
	m_id(id),
	m_isActive(1),
	m_periodLog(creationPeriod, bitDepth),
	m_bufferLogs() {

	if (bitDepth > (this->m_dataSizeInBytes * BYTE_SIZE)) {
		std::cerr << "ApproxSS Error: Bit Depth (" << bitDepth << "bits in Configuration " << configurationId << ") greater than Data Size (" << (this->m_dataSizeInBytes * BYTE_SIZE) << "bits in Buffer " << this->m_id << ")" << std::endl;
		PIN_ExitProcess(EXIT_FAILURE);
	}

	if (this->m_initialAddress > this->m_finalAddress) {
		std::cerr << "ApproxSS Error: On Buffer " << this->m_id << ".  Initial address (" << ((size_t) this->m_initialAddress) << ") must be less than final address (" << ((size_t) this->m_finalAddress) << ")" << std::endl; //static_cast<size_t>
		PIN_ExitProcess(EXIT_FAILURE);
	}

	if (this->size() < this->m_dataSizeInBytes) {
		std::cerr << "ApproxSS Error: On Buffer " << this->m_id << ". Buffer Size (" << this->size() << ") must be greater or equal to Data Size (" << this->m_dataSizeInBytes << ")" << std::endl;
		PIN_ExitProcess(EXIT_FAILURE);
	}
}

template <bool isPrecise>
TrackingBuffer<isPrecise>::~TrackingBuffer() {
	this->CleanLogs();
}

template <bool isPrecise>
void TrackingBuffer<isPrecise>::CleanLogs() { //for some reason, just calling .clear will cause a segmentation fault
	for (auto it = this->m_bufferLogs.cbegin(); it != this->m_bufferLogs.cend(); ) {
		it = this->m_bufferLogs.erase(it);
	}
}

template <bool isPrecise>
int64_t TrackingBuffer<isPrecise>::GetBufferId() const {
	return this->m_id;
}

//MUST LOCK
template <bool isPrecise>
void TrackingBuffer<isPrecise>::StoreCurrentPeriodLog() {
	const size_t bitDepth = this->GetBitDepth();
	auto [it, inserted] = this->m_bufferLogs.try_emplace(this->m_periodLog.m_period, this->m_periodLog, bitDepth);
	if (!inserted) {
		it->second.MergeFrom(this->m_periodLog, bitDepth);
	}
}

//WAS LOCKED
template <bool isPrecise>
void TrackingBuffer<isPrecise>::NextPeriod(const int64_t period) {
	this->ResetOrRestorePeriodLog(period);
}

template <bool isPrecise>
void TrackingBuffer<isPrecise>::ResetOrRestorePeriodLog(const int64_t period) {
	if (__builtin_expect(this->m_periodLog.m_period == period, 1)) {
		return; // same-period reactivation: m_periodLog is already live in place
	}
	this->StoreCurrentPeriodLog();
	this->m_periodLog.ResetCounts(period, this->GetBitDepth());
}

//MUST LOCK
//AND m_isActive MUST BE CHECKED!!!
template <bool isPrecise>
void TrackingBuffer<isPrecise>::ReactivateBuffer(const int64_t creationPeriod) {
	this->ResetOrRestorePeriodLog(creationPeriod);
}

template <bool isPrecise>
void TrackingBuffer<isPrecise>::WriteLogHeaderToFile(std::ofstream& outputLog, const std::string& basePadding /*= ""*/) const {
	const std::string padding = basePadding + '\t';
	outputLog << basePadding << "Buffer {" << std::endl;
	outputLog << padding << "Id: " << this->m_id << std::endl;
	outputLog << padding << "Precision: " << (isPrecise ? "Precise" : "Approximate") << std::endl;
	outputLog << padding << "Initial Address: " << (size_t) this->m_initialAddress << std::endl;	//static_cast<size_t>
	outputLog << padding << "Final Address: " << (size_t) this->m_finalAddress << std::endl;		//static_cast<size_t>
	outputLog << padding << "Configuration Id: " << this->GetConfigurationId() << std::endl;
	outputLog << padding << "Data Size (Bytes): " << this->m_dataSizeInBytes << std::endl;
	outputLog << padding << "Bit Depth: " << this->GetBitDepth() << std::endl;

	outputLog << padding << "Software/Proposed Size Bytes: " << this->GetSoftwareBufferSizeInBytes() << " / " << FormatDouble(CalculateProposedByteSize(this->GetNumberOfElements(), this->GetBitDepth())) << std::endl;
	outputLog << padding << "Elements: " << this->GetNumberOfElements() << std::endl << std::endl;
}

template <bool isPrecise>
void TrackingBuffer<isPrecise>::WriteAccessLogToFile(
	std::ofstream& outputLog,
	std::array<std::array<uint64_t, AccessTypes::Size>, AccessPrecision::Size>& totalTargetAccessesBytes
	IF_COMMA_PASSIVE_INJECTION(std::array<uint64_t, AccessPrecision::Size>& totalTargetPassiveTime),
	std::array<uint64_t, ErrorCategory::Size>& totalTargetInjections,
	const std::string& basePadding) const
{
	const std::string padding = basePadding + '\t';
	const size_t bitDepth     = this->GetBitDepth();

	outputLog << std::endl;
	this->WriteLogHeaderToFile(outputLog, basePadding);

	uint64_t activePeriodsCount = 0;
	std::array<std::array<uint64_t, AccessTypes::Size>, AccessPrecision::Size> bufferAccessedBytes;
	std::fill_n(&(bufferAccessedBytes[0][0]), AccessPrecision::Size * AccessTypes::Size, 0);

	#if ENABLE_PASSIVE_INJECTION
		std::array<uint64_t, AccessPrecision::Size> bufferPassiveTime{};
	#endif

	const InjectionConfigurationReference& referenceConfiguration = this->GetInjectionConfigurationReference();

	bool emittedLive = false;
	for (const auto& [periodKey, bufLog] : this->m_bufferLogs) {
		if (!emittedLive && this->m_periodLog.m_period <= periodKey) {
			++activePeriodsCount;
			if (this->m_periodLog.m_period == periodKey) {
				PeriodLog<isPrecise> merged(bufLog, bitDepth);
				merged.MergeFrom(this->m_periodLog, bitDepth);
				merged.WriteAccessLogToFile(
					outputLog, bitDepth, this->m_dataSizeInBytes, bufferAccessedBytes
					IF_COMMA_PASSIVE_INJECTION(bufferPassiveTime),
					totalTargetInjections, referenceConfiguration, padding);
				emittedLive = true;
				continue;
			}
			this->m_periodLog.WriteAccessLogToFile(
				outputLog, bitDepth, this->m_dataSizeInBytes, bufferAccessedBytes
				IF_COMMA_PASSIVE_INJECTION(bufferPassiveTime),
				totalTargetInjections, referenceConfiguration, padding);
			emittedLive = true;
		}
		++activePeriodsCount;
		bufLog.WriteAccessLogToFile(
			outputLog, bitDepth, this->m_dataSizeInBytes, bufferAccessedBytes
			IF_COMMA_PASSIVE_INJECTION(bufferPassiveTime),
			totalTargetInjections, referenceConfiguration, padding);
	}
	if (!emittedLive) {
		++activePeriodsCount;
		this->m_periodLog.WriteAccessLogToFile(
			outputLog, bitDepth, this->m_dataSizeInBytes, bufferAccessedBytes
			IF_COMMA_PASSIVE_INJECTION(bufferPassiveTime),
			totalTargetInjections, referenceConfiguration, padding);
	}

	#if ENABLE_PASSIVE_INJECTION
		const bool hasPassiveTime =
			(bufferPassiveTime[AccessPrecision::Precise] != 0) ||
			(bufferPassiveTime[AccessPrecision::Approximate] != 0);
	#else
		constexpr bool hasPassiveTime = false;
	#endif

	if (!IsAccessBufferCountVirgin(bufferAccessedBytes) || hasPassiveTime) {
		outputLog << padding << "Totals {" << std::endl;
		for (size_t i = 0; i < AccessPrecision::Size; ++i) {
			for (size_t j = 0; j < AccessTypes::Size; ++j) {
				if (bufferAccessedBytes[i][j]) {
					WriteAccessedBytesToFile(outputLog, bitDepth, this->m_dataSizeInBytes, bufferAccessedBytes[i][j], AccessTypesNames[j], /*"Buffer " +*/ AccessPrecisionNames[i], padding + "\t");
					totalTargetAccessesBytes[i][j] += bufferAccessedBytes[i][j];
				}
			}
		}
		#if ENABLE_PASSIVE_INJECTION
			for (size_t i = 0; i < AccessPrecision::Size; ++i) {
				if (bufferPassiveTime[i] != 0) {
					outputLog << padding << "\t" << AccessPrecisionNames[i]
					          << " Passive Time: " << bufferPassiveTime[i] << std::endl;
					totalTargetPassiveTime[i] += bufferPassiveTime[i];
				}
			}
		#endif
		outputLog << padding << "}\n" << std::endl;
	}

	outputLog << padding << "Active Periods: " << activePeriodsCount << std::endl;

	outputLog << basePadding << "}" << std::endl;
}

template <bool isPrecise>
void TrackingBuffer<isPrecise>::WriteEnergyLogToFile(std::ofstream& outputLog, std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size>& totalTargetEnergy, const ConsumptionProfile& respectiveConsumptionProfile, const std::string& basePadding) const {
	const std::string padding  = basePadding + '\t';
	const size_t bitDepth      = this->GetBitDepth();
	const size_t swBufferBytes = this->GetSoftwareBufferSizeInBytes();

	outputLog << std::endl;
	this->WriteLogHeaderToFile(outputLog, basePadding);

	uint64_t activePeriodsCount = 0;
	std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> bufferEnergy;
	std::fill_n(bufferEnergy.data()->data(), ConsumptionType::Size * ErrorCategory::Size, -std::numeric_limits<double>::denorm_min());

	bool emittedLive = false;
	for (const auto& [periodKey, bufLog] : this->m_bufferLogs) {
		if (!emittedLive && this->m_periodLog.m_period <= periodKey) {
			++activePeriodsCount;
			if (this->m_periodLog.m_period == periodKey) {
				PeriodLog<isPrecise> merged(bufLog, bitDepth);
				merged.MergeFrom(this->m_periodLog, bitDepth);
				merged.WriteEnergyLogToFile(outputLog, bufferEnergy, respectiveConsumptionProfile, bitDepth, this->m_dataSizeInBytes, swBufferBytes, padding);
				emittedLive = true;
				continue;
			}
			this->m_periodLog.WriteEnergyLogToFile(outputLog, bufferEnergy, respectiveConsumptionProfile, bitDepth, this->m_dataSizeInBytes, swBufferBytes, padding);
			emittedLive = true;
		}
		++activePeriodsCount;
		bufLog.WriteEnergyLogToFile(outputLog, bufferEnergy, respectiveConsumptionProfile, bitDepth, this->m_dataSizeInBytes, swBufferBytes, padding);
	}
	if (!emittedLive) {
		++activePeriodsCount;
		this->m_periodLog.WriteEnergyLogToFile(outputLog, bufferEnergy, respectiveConsumptionProfile, bitDepth, this->m_dataSizeInBytes, swBufferBytes, padding);
	}

	if (WasEnergySpent(bufferEnergy)) {
		outputLog << padding << "Total {" << std::endl;

		WriteEnergyConsumptionToLogFile(outputLog, bufferEnergy, respectiveConsumptionProfile.HasReferenceValues(), true, padding + '\t');
		//WriteEnergyConsumptionSavingsToLogFile(outputLog, bufferEnergy, respectiveConsumptionProfile.HasReferenceValues(), true, padding);
		AddEnergyConsumption(totalTargetEnergy, bufferEnergy);

		outputLog << padding << "}\n" << std::endl;
	}

	outputLog << padding << "Active Periods: " << activePeriodsCount << std::endl;

	outputLog << basePadding << "}" << std::endl;
}

template class TrackingBuffer<false>;
template class TrackingBuffer<true>;