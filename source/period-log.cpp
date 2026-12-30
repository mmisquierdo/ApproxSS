#include "period-log.h"
#include <sstream>

template <bool isPrecise>
PeriodLog<isPrecise>::PeriodLog(const PeriodLog<isPrecise>& other, const size_t bitDepth) :
	m_period(other.m_period),
	m_accessedBytesCount(other.m_accessedBytesCount)
#if ENABLE_PASSIVE_INJECTION
	, m_passiveTimeCount(other.m_passiveTimeCount)
#endif
{
	#if LOG_FAULTS
		for (size_t i = 0; i < ErrorCategory::Size; ++i) {
			this->m_errorsCountsByBit[i] = std::make_unique<uint64_t[]>(bitDepth);
			std::copy_n(other.m_errorsCountsByBit[i].get(), bitDepth, this->m_errorsCountsByBit[i].get());
		}
	#else
		(void)bitDepth;
	#endif
}

template <bool isPrecise>
PeriodLog<isPrecise>::PeriodLog(const int64_t period, const size_t bitDepth) {
	#if LOG_FAULTS
		for (size_t i = 0; i < ErrorCategory::Size; ++i) {
			this->m_errorsCountsByBit[i] = std::make_unique<uint64_t[]>(bitDepth);
		}
	#endif

	this->ResetCounts(period, bitDepth);
}

template <bool isPrecise>
void PeriodLog<isPrecise>::ResetCounts(const int64_t period, const size_t bitDepth) {
	this->m_period = period;
	this->m_accessedBytesCount.fill({});
#if ENABLE_PASSIVE_INJECTION
	this->m_passiveTimeCount.fill(0);
#endif

	#if LOG_FAULTS
		for (size_t i = 0; i < ErrorCategory::Size; ++i) {
			std::fill_n(this->m_errorsCountsByBit[i].get(), bitDepth, 0);
		}
	#else
		(void)bitDepth;
	#endif
}

template <bool isPrecise>
void PeriodLog<isPrecise>::MergeFrom(const PeriodLog<isPrecise>& other, const size_t bitDepth) {
	for (size_t i = 0; i < this->m_accessedBytesCount.size(); ++i) {
		for (size_t j = 0; j < this->m_accessedBytesCount[i].size(); ++j) {
			this->m_accessedBytesCount[i][j] += other.m_accessedBytesCount[i][j];
		}
	}

	#if ENABLE_PASSIVE_INJECTION
		for (size_t i = 0; i < this->m_passiveTimeCount.size(); ++i) {
			this->m_passiveTimeCount[i] += other.m_passiveTimeCount[i];
		}
	#endif

	#if LOG_FAULTS
		for (size_t i = 0; i < ErrorCategory::Size; ++i) {
			uint64_t* const dst       = this->m_errorsCountsByBit[i].get();
			const uint64_t* const src = other.m_errorsCountsByBit[i].get();
			for (size_t b = 0; b < bitDepth; ++b) {
				dst[b] += src[b];
			}
		}
	#else
		(void)bitDepth;
	#endif
}

template <bool isPrecise>
void PeriodLog<isPrecise>::IncreaseAccess(const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread), const size_t type, const size_t size /*in bytes*/) {
	#if PIN_LOCKED
		if (isBufferInThread) {
	#endif

	this->m_accessedBytesCount[isThreadInjectionEnabled][type] += size;

	#if PIN_LOCKED
		}
	#endif
}

#if ENABLE_PASSIVE_INJECTION
	template <bool isPrecise>
	void PeriodLog<isPrecise>::IncreasePassiveTime(
		const bool isApproximate
		IF_COMMA_PIN_LOCKED(const bool isBufferInThread),
		const uint64_t elapsedTime)
	{
		#if PIN_LOCKED
			if (!isBufferInThread) { return; }
		#endif
		if constexpr (isPrecise) {
			this->m_passiveTimeCount[AccessPrecision::Precise] += elapsedTime;
		} else {
			this->m_passiveTimeCount[isApproximate ? AccessPrecision::Approximate : AccessPrecision::Precise] += elapsedTime;
		}
	}
#endif

template <bool isPrecise>
bool PeriodLog<isPrecise>::IsVirgin() const {
	if (!IsAccessBufferCountVirgin(this->m_accessedBytesCount)) {
		return false;
	}
	#if ENABLE_PASSIVE_INJECTION
		for (const uint64_t t : this->m_passiveTimeCount) {
			if (t != 0) {
				return false;
			}
		}
	#endif
	return true;
}

#if LOG_FAULTS
	template <bool isPrecise>
	uint64_t* PeriodLog<isPrecise>::GetErrorCountsByBit(const size_t errorCat) const {
		return this->m_errorsCountsByBit[errorCat].get();
	}

	template <bool isPrecise>
	void PeriodLog<isPrecise>::WriteAndSumIndividualInjectionArray(std::ofstream &outputLog, const std::string errorType, const size_t bitDepth, uint64_t &bufferTotalInjected, uint64_t const *const injectedByBit, const std::string &basePadding /*= ""*/) const {
		const std::string padding = basePadding + '\t';

		std::ostringstream oss;

		oss << padding << errorType << " errors by bit {" << std::endl;

		uint64_t periodTotalInjected = 0;
		for (size_t i = 0; i < bitDepth; ++i) {
			if (injectedByBit[i]) {
				oss << padding << "\t" << i << ": " << injectedByBit[i] << std::endl;
			}
			periodTotalInjected += injectedByBit[i];
		}

		oss << padding << "}" << std::endl;

		oss << '\n' << padding << "Total: " << periodTotalInjected << std::endl;
		bufferTotalInjected += periodTotalInjected;

		oss << std::endl;

		if (periodTotalInjected) {
			outputLog << oss.str();
		}
	}
#endif

template <bool isPrecise>
void PeriodLog<isPrecise>::WriteAccessLogToFile(
	std::ofstream& outputLog,
	const size_t bitDepth,
	const size_t dataSizeInBytes,
	std::array<std::array<uint64_t, AccessTypes::Size>, AccessPrecision::Size>& bufferAccessedBytes
	IF_COMMA_PASSIVE_INJECTION(std::array<uint64_t, AccessPrecision::Size>& bufferPassiveTime),
	std::array<uint64_t, ErrorCategory::Size>& totalTargetInjections,
	const InjectionConfigurationReference& injectorConfigurationReference,
	const std::string& basePadding /*= ""*/) const
{
	if (this->IsVirgin()) {
		return;
	}

	const std::string padding = basePadding + '\t';

	outputLog << basePadding << "Period Id: " << this->m_period << " {" << std::endl;

	for (size_t i = 0; i < this->m_accessedBytesCount.size(); ++i) {
		for (size_t j = 0; j < this->m_accessedBytesCount[i].size(); ++j) {
			if (this->m_accessedBytesCount[i][j]) {
				WriteAccessedBytesToFile(outputLog, bitDepth, dataSizeInBytes, this->m_accessedBytesCount[i][j], AccessTypesNames[j], /*" Period " +*/ AccessPrecisionNames[i], padding);
				bufferAccessedBytes[i][j] += this->m_accessedBytesCount[i][j];
			}
		}
	}
	//outputLog << std::endl;

	#if ENABLE_PASSIVE_INJECTION
		for (size_t i = 0; i < this->m_passiveTimeCount.size(); ++i) {
			if (this->m_passiveTimeCount[i] != 0) {
				outputLog << padding << AccessPrecisionNames[i]
				          << " Passive Time: " << this->m_passiveTimeCount[i] << std::endl;
				bufferPassiveTime[i] += this->m_passiveTimeCount[i];
			}
		}
	#endif

	#if LOG_FAULTS
		outputLog << std::endl;
		outputLog << padding << "Injections {" << std::endl;
		for (size_t i = 0; i < ErrorCategory::Size; ++i) {
			this->WriteAndSumIndividualInjectionArray(outputLog, ErrorCategoryNames[i], bitDepth, totalTargetInjections[i], this->GetErrorCountsByBit(i), padding);
		}
		outputLog << padding << "}" << std::endl;
	#endif

	outputLog << basePadding << "}" << std::endl;
	outputLog << std::endl;
}

template <bool isPrecise>
void PeriodLog<isPrecise>::CalculateEnergyConsumptionByErrorCategory(std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> &periodEnergy, const ConsumptionProfile &respectiveConsumptionProfile, const size_t bitDepth, const size_t dataSizeInBytes, const size_t consumptionTypeIndex, const size_t errorCat, const size_t softwareProcessedBytes) const {
	const bool NaN = (consumptionTypeIndex == ConsumptionType::Precise) && (!respectiveConsumptionProfile.HasReferenceValues());

	if (!NaN) {
		const double energy = respectiveConsumptionProfile.EstimateEnergyConsumption(softwareProcessedBytes, bitDepth, dataSizeInBytes, consumptionTypeIndex, errorCat);

		periodEnergy[consumptionTypeIndex][errorCat] = energy;
	} else {
		periodEnergy[consumptionTypeIndex][errorCat] = -std::numeric_limits<double>::denorm_min();
	}
}

template <bool isPrecise>
void PeriodLog<isPrecise>::CalculatePeriodEnergyConsumption(std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> &periodEnergy, const ConsumptionProfile &respectiveConsumptionProfile, const size_t bitDepth, const size_t dataSizeInBytes, const size_t bufferSizeInBytes) const {
	for (size_t consumptionTypeIndex = 0; consumptionTypeIndex < this->m_accessedBytesCount.size() /*ConsumptionType::Size*/; ++consumptionTypeIndex) {
		for (size_t accessType = 0; accessType < this->m_accessedBytesCount[consumptionTypeIndex].size(); ++accessType) {
			this->CalculateEnergyConsumptionByErrorCategory(periodEnergy, respectiveConsumptionProfile, bitDepth, dataSizeInBytes, consumptionTypeIndex, accessType, this->m_accessedBytesCount[consumptionTypeIndex][accessType]);
		}

		#if ENABLE_PASSIVE_INJECTION
			const uint64_t passiveTime = this->m_passiveTimeCount[consumptionTypeIndex];
			if (passiveTime != 0) {
				const bool isNaN = (consumptionTypeIndex == ConsumptionType::Precise) &&
				                   (!respectiveConsumptionProfile.HasReferenceValues());
				if (!isNaN) {
					periodEnergy[consumptionTypeIndex][ErrorCategory::Passive] =
						respectiveConsumptionProfile.EstimatePassiveEnergyConsumption(
							bufferSizeInBytes, bitDepth, dataSizeInBytes, passiveTime, consumptionTypeIndex);
				} else {
					periodEnergy[consumptionTypeIndex][ErrorCategory::Passive] =
						-std::numeric_limits<double>::denorm_min();
				}
			}
		#endif
	}
}

template <bool isPrecise>
void PeriodLog<isPrecise>::WriteEnergyLogToFile(std::ofstream &outputLog, std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> &bufferEnergy, const ConsumptionProfile &respectiveConsumptionProfile, const size_t bitDepth, const size_t dataSizeInBytes, const size_t bufferSizeInBytes, const std::string &basePadding /*= ""*/) const {
	const std::string padding = basePadding + '\t';

	std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> periodEnergy;
	std::fill_n(periodEnergy.data()->data(), ConsumptionType::Size * ErrorCategory::Size, -std::numeric_limits<double>::denorm_min());

	this->CalculatePeriodEnergyConsumption(periodEnergy, respectiveConsumptionProfile, bitDepth, dataSizeInBytes, bufferSizeInBytes);

	if (WasEnergySpent(periodEnergy)) {
		outputLog << basePadding << "Period Id: " << this->m_period << " {" << std::endl;

		WriteEnergyConsumptionToLogFile(outputLog, periodEnergy, respectiveConsumptionProfile.HasReferenceValues(), true, padding);

		//WriteEnergyConsumptionSavingsToLogFile(outputLog, periodEnergy, respectiveConsumptionProfile.HasReferenceValues(), true, padding);

		AddEnergyConsumption(bufferEnergy, periodEnergy);

		outputLog << basePadding << "}" << std::endl;
		outputLog << std::endl;
	}
}

void WriteEnergyConsumptionToLogFile(std::ofstream &outputLog, const std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> &energy, const bool hasReferenceValues, const bool checkNaN /*= true*/, const std::string &basePadding /*= ""*/) {
	//const std::string padding = basePadding + '\t';

	for (size_t consumptionTypeIndex = 0; consumptionTypeIndex < ConsumptionType::Size; ++consumptionTypeIndex) {
		for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
			if (WasEnergySpent(energy[consumptionTypeIndex][errorCat])) {
				WriteEnergyToFile(outputLog, energy[consumptionTypeIndex][errorCat], ErrorCategoryNames[errorCat], ConsumptionTypeNames[consumptionTypeIndex], basePadding);
			}
		}
	}
}

//void WriteEnergyConsumptionSavingsToLogFile(std::ofstream &outputLog, std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> &energy, const bool hasReferenceValues, const bool checkNaN /*= true*/, const std::string &basePadding /*= ""*/) {
/*	const std::string padding = basePadding + '\t';

	outputLog << basePadding << "ENERGY CONSUMPTION SAVINGS" << std::endl;
	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		outputLog << padding << ErrorCategoryNames[errorCat] << ": ";

		if ((checkNaN && !hasReferenceValues) || energy[ConsumptionType::Precise][errorCat] == 0) {
			outputLog << "NaN";
		} else {
			outputLog << (100 - ((energy[ConsumptionType::Approximate][errorCat] / energy[ConsumptionType::Precise][errorCat]) * 100)) << '%';
		}

		outputLog << std::endl;
	}
}*/

void AddEnergyConsumption(std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size>& destination, const std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size>& source) {
	for (size_t consumptionTypeIndex = 0; consumptionTypeIndex < ConsumptionType::Size; ++consumptionTypeIndex) {
		for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
			if (WasEnergySpent(destination[consumptionTypeIndex][errorCat])) {
				if (WasEnergySpent(source[consumptionTypeIndex][errorCat])) {
					destination[consumptionTypeIndex][errorCat] += source[consumptionTypeIndex][errorCat];
				} else {
					//nothing
				}
			} else {
				if (WasEnergySpent(source[consumptionTypeIndex][errorCat])) {
					destination[consumptionTypeIndex][errorCat] = source[consumptionTypeIndex][errorCat];
				} else {
					//nothing
				}
			}
		}
	}
}

double CalculateProposedByteSize(const size_t elementCount, const size_t bitDepth) {
	return (static_cast<double>(elementCount) * bitDepth) / BYTE_SIZE;
}

bool IsAccessBufferCountVirgin(const std::array<std::array<uint64_t, AccessTypes::Size>, 1>& accessBuffer) {
	for (size_t i = 0; i < accessBuffer.size(); ++i) {
		for (size_t j = 0; j < accessBuffer[i].size(); ++j) {
			if (accessBuffer[i][j] != 0) {
				return false;
			}
		}
	}

	return true;
}

bool IsAccessBufferCountVirgin(const std::array<std::array<uint64_t, AccessTypes::Size>, AccessPrecision::Size>& accessBuffer) {
	for (size_t i = 0; i < accessBuffer.size(); ++i) {
		for (size_t j = 0; j < accessBuffer[i].size(); ++j) {
			if (accessBuffer[i][j] != 0) {
				return false;
			}
		}
	}

	return true;
}

bool WasEnergySpent(const double& energy) {
	return energy > 0;
}

bool WasEnergySpent(const std::array<double, ErrorCategory::Size> &energy) {
	for (size_t i = 0; i < ErrorCategory::Size; ++i) {
		if (WasEnergySpent(energy[i])) {
			return true;
		}
	}

	return false;
}

bool WasEnergySpent(const std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size> &energy) {
	for (size_t i = 0; i < ConsumptionType::Size; ++i) {
		if (WasEnergySpent(energy[i])) {
			return true;
		}
	}

	return false;
}

void WriteAccessedBytesToFile(std::ofstream &outputLog, const size_t bitDepth, const size_t dataSizeInBytes, const uint64_t accessedBytes, const std::string &accessedType, const std::string &accessScope, const std::string &padding /*= ""*/) {
	outputLog << padding << accessScope << " " << accessedType << " Software/Proposed Bytes: " << accessedBytes << " / " << FormatDouble(CalculateProposedByteSize(accessedBytes / dataSizeInBytes, bitDepth)) << std::endl;
}

void WriteEnergyToFile(std::ofstream& outputLog, const double energy, const std::string_view errorCat, const std::string_view consumptionType, const std::string_view padding /*= ""*/) {
	outputLog << padding << consumptionType << " " << errorCat << ": ";

	if (WasEnergySpent(energy)) {
		outputLog << FormatDouble(energy) << "pJ";
	} else {
		outputLog << "NaN";
	}

	outputLog << std::endl;
}

std::string FormatDouble(const double value) {
	std::ostringstream oss;

	oss << std::fixed << std::setprecision(6) << value;
	std::string str = oss.str();

	if (str.find('.') != std::string::npos) {
		str.erase(str.find_last_not_of('0') + 1, std::string::npos);

		if (str.back() == '.') {
			str.pop_back();
		}
	}

	return str;
}

template class PeriodLog<false>;
template class PeriodLog<true>;