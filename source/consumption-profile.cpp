#include "consumption-profile.h"

ConsumptionProfile::ConsumptionProfile(const int64_t configurationId) : m_configurationId(configurationId) {}

int64_t ConsumptionProfile::GetConfigurationId() const {
	return this->m_configurationId;
}

bool ConsumptionProfile::HasReferenceValues() const {
	return this->m_hasReferenceValues;
}

void ConsumptionProfile::SetHasReference(const bool hasReference) {
	this->m_hasReferenceValues = hasReference;
}

void ConsumptionProfile::StringfyConsumptionValues(std::string& s, const std::string& lineStart, const size_t consumptionType) const {
	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		s += lineStart + ErrorCategoryNames[errorCat] + "Consumption:";

		s += " " + std::to_string(this->m_consumptionValues[consumptionType][errorCat]) + "pJ;";

		s += "\n";
	}
}


std::string ConsumptionProfile::toString(const std::string& lineStart /*= ""*/) const {
	std::string s = "";
	s += lineStart + "ConfigurationId: " + std::to_string(this->m_configurationId) + "\n";

	if (this->HasReferenceValues()) {
		s += lineStart + "REFERENCE_VALUES\n";
		this->StringfyConsumptionValues(s, lineStart, ConsumptionType::Precise);
	} else {
		s += lineStart + "NO_REFERENCE_VALUES\n";
	}

	s += lineStart + "APPROXIMATE_VALUES\n";
	this->StringfyConsumptionValues(s, lineStart, ConsumptionType::Approximate);

	return s;
}

double ConsumptionProfile::EstimateEnergyConsumption(const size_t softwareProcessedBytes, const size_t bitDepth, const size_t dataSizeInBytes, const size_t consumptionTypeIndex, const size_t errorCat, const size_t berIndex /*= 0*/) const {
	const double proposedProcessedBytes = (static_cast<double>(softwareProcessedBytes) / static_cast<double>(dataSizeInBytes)) * (static_cast<double>(bitDepth)) / static_cast<double>(BYTE_SIZE);
	
	const double byteConsumptionValue = this->m_consumptionValues[consumptionTypeIndex][errorCat];

	return proposedProcessedBytes * byteConsumptionValue;
}

void ConsumptionProfile::SetConsumptionValue(const size_t consumptionType, const size_t errorCat, const double consumptionValue) {
	this->m_consumptionValues[consumptionType][errorCat]		= consumptionValue;
}

double ConsumptionProfile::GetConsumptionValue(const size_t consumptionType, const size_t errorCat) const {
	return this->m_consumptionValues[consumptionType][errorCat];
}
