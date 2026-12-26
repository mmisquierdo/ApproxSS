#include "consumption-profile.h"

void ConsumptionProfile::AppendConsumptionValues(std::string& s, std::string_view lineStart, const size_t consumptionType) const {
	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		s += lineStart;
		s += ErrorCategoryNames[errorCat];
		s += "Consumption: ";
		s += std::to_string(m_consumptionValues[consumptionType][errorCat]);
		s += "pJ;\n";
	}
}

std::string ConsumptionProfile::toString(std::string_view lineStart) const {
	std::string s;
	s += lineStart;
	s += "ConfigurationId: ";
	s += std::to_string(m_configurationId);
	s += '\n';

	if (m_hasReferenceValues) {
		s += lineStart;
		s += "REFERENCE_VALUES\n";
		AppendConsumptionValues(s, lineStart, ConsumptionType::Precise);
	} else {
		s += lineStart;
		s += "NO_REFERENCE_VALUES\n";
	}

	s += lineStart;
	s += "APPROXIMATE_VALUES\n";
	AppendConsumptionValues(s, lineStart, ConsumptionType::Approximate);

	return s;
}