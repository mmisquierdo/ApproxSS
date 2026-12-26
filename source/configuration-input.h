#ifndef CONFIGURATION_INPUT_H
#define CONFIGURATION_INPUT_H

#include "pin.H"

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "compiling-options.h"
#include "consumption-profile.h"
#include "injector-configuration.h"

enum class InjectorFieldCode {
	ConfigurationId,
	BitDepth,
	LSBDropped,
	ReadBer,
	WriteBer,
	PassiveBer,
	NOT_FOUND
};

inline constexpr std::array<std::pair<InjectorFieldCode, std::string_view>, 6>
	InjectorFieldCodeNames{{
		{InjectorFieldCode::ConfigurationId, "ConfigurationId"},
		{InjectorFieldCode::BitDepth,        "BitDepth"},
		{InjectorFieldCode::LSBDropped,      "LSBDropped"},
		{InjectorFieldCode::ReadBer,         "ReadBer"},
		{InjectorFieldCode::WriteBer,        "WriteBer"},
		{InjectorFieldCode::PassiveBer,      "PassiveBer"},
	}};

struct ConsumptionFieldCode {
	static constexpr size_t ConfigurationId     = (size_t{1} << 0);
	static constexpr size_t NO_REFERENCE_VALUES = (size_t{1} << 1);
	static constexpr size_t REFERENCE_VALUES    = (size_t{1} << 2);
	static constexpr size_t APPROXIMATE_VALUES  = (size_t{1} << 3);
	static constexpr size_t ReadConsumption     = (size_t{1} << 4);
	static constexpr size_t WriteConsumption    = (size_t{1} << 5);
	static constexpr size_t PassiveConsumption  = (size_t{1} << 6);
	static constexpr size_t END_PROFILE         = (size_t{1} << 7);
	static constexpr size_t NOT_FOUND           = (size_t{1} << 8);
};

inline constexpr std::array<std::pair<size_t, std::string_view>, 8>
	ConsumptionFieldCodeNames{{
		{ConsumptionFieldCode::ConfigurationId,     "ConfigurationId"},
		{ConsumptionFieldCode::NO_REFERENCE_VALUES, "NO_REFERENCE_VALUES"},
		{ConsumptionFieldCode::REFERENCE_VALUES,    "REFERENCE_VALUES"},
		{ConsumptionFieldCode::APPROXIMATE_VALUES,  "APPROXIMATE_VALUES"},
		{ConsumptionFieldCode::ReadConsumption,     "ReadConsumption"},
		{ConsumptionFieldCode::WriteConsumption,    "WriteConsumption"},
		{ConsumptionFieldCode::PassiveConsumption,  "PassiveConsumption"},
		{ConsumptionFieldCode::END_PROFILE,         "END_PROFILE"},
	}};

namespace StringHandling {
	void lTrim(std::string& s);
	void rTrim(std::string& s);
	void trim(std::string& s);
	std::string trim(std::string&& s);

	void toLower(std::string& s);
	std::string toLower(std::string&& s);

	bool iequals(const std::string_view a, const std::string_view b);
}

namespace PintoolInput {
	size_t AssertConsumptionFieldCode(const std::string_view s,
	                                  const size_t expectedFieldCodes,
	                                  const size_t lineCount);
	InjectorFieldCode GetInjectorFieldCode(const std::string_view s);
	size_t GetConsumptionFieldCode(const std::string_view s);
	size_t ErrorCategoryToConsumptionFieldCode(const size_t errorCat);
	std::string GetExpectedConsumptionFieldsNames(const size_t expectedFieldCodes);

	size_t CountCharacter(const std::string_view values,
	                      const size_t lineCount,
	                      const char character = ';',
	                      const size_t minCharCount = 0,
	                      const size_t maxCharCount = std::numeric_limits<size_t>::max());

	void ProcessBerConfiguration(const std::string& values,
	                             const size_t lineCount,
	                             const size_t bitDepth,
	                             std::unique_ptr<double[]>& out);
	void ProcessBerConfiguration(const std::string& value,
	                             const size_t lineCount,
	                             std::pair<double, double>& out);
	void ProcessBerConfiguration(const std::string& value,
	                             const size_t lineCount,
	                             double& out);
	ErrorTypeStore ProcessBerConfiguration(const std::string& values,
	                                       const size_t lineCount,
	                                       [[maybe_unused]] const size_t bitDepth);

	void ProcessConsumptionValue(const std::string& value,
	                             const size_t lineCount,
	                             double& out);
	void ProcessConsumptionValues(std::ifstream& inputFile,
	                              std::string& line,
	                              size_t& lineCount,
	                              std::array<double, ErrorCategory::Size>& outValues);
	double ProcessConsumptionEntry(const std::string& values, const size_t lineCount);

	void SeparateStringOn(const std::string& inputLine,
	                      const size_t lineCount,
	                      std::string& firstPart,
	                      std::string& secondPart,
	                      const char separator);

	void ProcessInjectorConfiguration(const std::string& configurationFilename);
	void ProcessEnergyProfile(const std::string& profileFilename);

	bool GetNextValidLine(std::ifstream& inputFile, std::string& line, size_t& lineCount);
}

#endif /* CONFIGURATION_INPUT_H */