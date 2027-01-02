#include "configuration-input.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

int64_t ParseInt64(const std::string& text, const size_t lineCount, const char* const context) {
	if (text.empty()) {
		std::cerr << "ApproxSS Error: empty integer for " << context
		          << ". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
		return 0;
	}

	errno = 0;
	char* endPtr = nullptr;
	const long long val = std::strtoll(text.c_str(), &endPtr, 10);

	if (errno == ERANGE || endPtr == text.c_str() || *endPtr != '\0' ||
	    val < std::numeric_limits<int64_t>::min() ||
	    val > std::numeric_limits<int64_t>::max()) {
		std::cerr << "ApproxSS Error: invalid integer for " << context
		          << ". Found: \"" << text << "\". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
		return 0;
	}

	return static_cast<int64_t>(val);
}

double ParseDouble(const std::string& text, const size_t lineCount, const char* const context) {
	if (text.empty()) {
		std::cerr << "ApproxSS Error: empty floating-point value for " << context
		          << ". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
		return 0.0;
	}

	errno = 0;
	char* endPtr = nullptr;
	const double val = std::strtod(text.c_str(), &endPtr);

	if (errno == ERANGE || endPtr == text.c_str() || *endPtr != '\0' || !std::isfinite(val)) {
		std::cerr << "ApproxSS Error: invalid floating-point value for " << context
		          << ". Found: \"" << text << "\". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
		return 0.0;
	}

	return val;
}

void RequireNextValidLine(std::ifstream& inputFile,
                          std::string& line,
                          size_t& lineCount,
                          const char* const context) {
	if (!PintoolInput::GetNextValidLine(inputFile, line, lineCount)) {
		std::cerr << "ApproxSS Error: unexpected end of file while reading " << context
		          << ". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}
}

struct PendingBer {
	std::string rawValue;
	size_t lineCount = 0;
	bool present = false;
};

struct PendingInjectorConfig {
	int64_t id = 0;
	size_t bitDepth = 8;
#if LSB_DROPPING
	size_t lsbDropped = 0;
#endif
	std::array<PendingBer, ErrorCategory::Size> rawBers{};
	bool hasAnyField = false;
};

} // namespace

/////////////////////////////////////////////////////////////////////////
//                          StringHandling
/////////////////////////////////////////////////////////////////////////

void StringHandling::lTrim(std::string& s) {
	s.erase(s.begin(), std::find_if(s.begin(), s.end(), [](const unsigned char ch) {
		return !std::isspace(ch);
	}));
}

void StringHandling::rTrim(std::string& s) {
	s.erase(std::find_if(s.rbegin(), s.rend(), [](const unsigned char ch) {
		return !std::isspace(ch);
	}).base(), s.end());
}

void StringHandling::trim(std::string& s) {
	rTrim(s);
	lTrim(s);
}

std::string StringHandling::trim(std::string&& s) {
	trim(s);
	return std::move(s);
}

void StringHandling::toLower(std::string& s) {
	std::transform(s.begin(), s.end(), s.begin(), [](const unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
}

std::string StringHandling::toLower(std::string&& s) {
	toLower(s);
	return std::move(s);
}

bool StringHandling::iequals(const std::string_view a, const std::string_view b) {
	if (a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); ++i) {
		if (std::tolower(static_cast<unsigned char>(a[i])) !=
		    std::tolower(static_cast<unsigned char>(b[i]))) {
			return false;
		}
	}
	return true;
}

/////////////////////////////////////////////////////////////////////////
//                           PintoolInput
/////////////////////////////////////////////////////////////////////////

InjectorFieldCode PintoolInput::GetInjectorFieldCode(const std::string_view s) {
	for (const auto& [code, field] : InjectorFieldCodeNames) {
		if (StringHandling::iequals(s, field)) {
			return code;
		}
	}
	return InjectorFieldCode::NOT_FOUND;
}

size_t PintoolInput::ErrorCategoryToConsumptionFieldCode(const size_t errorCat) {
	static constexpr std::array<size_t, ErrorCategory::Size> kMapping = {
		ConsumptionFieldCode::ReadConsumption,
		ConsumptionFieldCode::WriteConsumption,
#if ENABLE_PASSIVE_INJECTION
		ConsumptionFieldCode::PassiveConsumption,
#endif
	};
	assert(errorCat < ErrorCategory::Size);
	return kMapping[errorCat];
}

size_t PintoolInput::GetConsumptionFieldCode(const std::string_view s) {
	for (const auto& [code, field] : ConsumptionFieldCodeNames) {
		if (StringHandling::iequals(s, field)) {
			return code;
		}
	}
	return ConsumptionFieldCode::NOT_FOUND;
}

std::string PintoolInput::GetExpectedConsumptionFieldsNames(const size_t expectedFieldCodes) {
	std::string fields;

	for (const auto& [code, fieldName] : ConsumptionFieldCodeNames) {
		if ((expectedFieldCodes & code) != 0) {
			if (!fields.empty()) {
				fields += " or ";
			}
			fields += '"';
			fields += fieldName;
			fields += '"';
		}
	}

	return fields;
}

size_t PintoolInput::AssertConsumptionFieldCode(const std::string_view s,
                                                const size_t expectedFieldCodes,
                                                const size_t lineCount) {
	const size_t receivedFieldCode = GetConsumptionFieldCode(s);

	if ((receivedFieldCode & expectedFieldCodes) != 0) {
		return receivedFieldCode;
	}

	std::cerr << "ApproxSS Error: malformed profile. Expected: "
	          << GetExpectedConsumptionFieldsNames(expectedFieldCodes)
	          << ". Found: \"" << s << "\". Line: " << lineCount << ".\n";
	PIN_ExitProcess(EXIT_FAILURE);
	return 0;
}

size_t PintoolInput::CountCharacter(const std::string_view values,
                                    const size_t lineCount,
                                    const char character,
                                    const size_t minCharCount,
                                    const size_t maxCharCount) {
	const size_t count = static_cast<size_t>(std::count(values.begin(), values.end(), character));

	if (count < minCharCount) {
		std::cerr << "ApproxSS Error: Found fewer separators (\"" << character
		          << "\") than expected. Line: " << lineCount
		          << ". Found: " << count << ". Minimum: " << minCharCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	if (count > maxCharCount) {
		std::cerr << "ApproxSS Error: Found more separators (\"" << character
		          << "\") than supported. Line: " << lineCount
		          << ". Found: " << count << ". Maximum: " << maxCharCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	return count;
}

void PintoolInput::ProcessBerConfiguration(const std::string& value,
                                           const size_t lineCount,
                                           std::pair<double, double>& out) {
	std::string mean;
	std::string standardDeviation;

	SeparateStringOn(value, lineCount, mean, standardDeviation, ' ');

	out.first  = ParseDouble(mean, lineCount, "BER mean");
	out.second = ParseDouble(standardDeviation, lineCount, "BER standard deviation");
}

void PintoolInput::ProcessBerConfiguration(const std::string& value,
                                           const size_t lineCount,
                                           double& out) {
	out = ParseDouble(value, lineCount, "BER");
	if (out < 0.0 || out >= 1.0) {
		std::cerr << "ApproxSS Error: Bit Error Rates (BERs) must be in [0.0, 1.0). Found: "
		          << out << ". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}
}

void PintoolInput::ProcessBerConfiguration(const std::string& values,
                                           const size_t lineCount,
                                           const size_t bitDepth,
                                           std::unique_ptr<double[]>& out) {
	const size_t berCount = CountCharacter(values, lineCount, ',') + 1;

	if (berCount == 1) {
		double tempBer = 0.0;
		ProcessBerConfiguration(values, lineCount, tempBer);

		if (tempBer == 0.0) {
			out.reset();
			return;
		}

		out = std::make_unique<double[]>(bitDepth);
		std::fill_n(out.get(), bitDepth, tempBer);
		return;
	}

	if (berCount != bitDepth) {
		std::cerr << "ApproxSS Error: the number of element Bit Error Rates (BERs) differs "
		             "from the set bit depth. Found: " << berCount
		          << " instead of " << bitDepth << ". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	out = std::make_unique<double[]>(bitDepth);

	size_t start = 0;
	for (size_t i = 0; i < bitDepth; ++i) {
		const size_t commaPos = values.find(',', start);
		const size_t len = (commaPos == std::string::npos)
		                       ? (values.size() - start)
		                       : (commaPos - start);
		const std::string token = StringHandling::trim(values.substr(start, len));

		double tempBer = 0.0;
		ProcessBerConfiguration(token, lineCount, tempBer);
		out[i] = tempBer;

		if (commaPos != std::string::npos) {
			start = commaPos + 1;
		}
	}
}

ErrorTypeStore PintoolInput::ProcessBerConfiguration(const std::string& values,
                                                     const size_t lineCount,
                                                     [[maybe_unused]] const size_t bitDepth) {
	CountCharacter(values, lineCount, ';', 1, 1);
	const std::string cleanValue = StringHandling::trim(values.substr(0, values.find(';')));

	ErrorTypeStore ber{};
#if MULTIPLE_BER_ELEMENT
	ProcessBerConfiguration(cleanValue, lineCount, bitDepth, ber);
#else
	ProcessBerConfiguration(cleanValue, lineCount, ber);
#endif
	return ber;
}

void PintoolInput::ProcessConsumptionValue(const std::string& value,
                                           const size_t lineCount,
                                           double& out) {
	out = ParseDouble(value, lineCount, "energy consumption");
	if (out < 0.0) {
		std::cerr << "ApproxSS Error: energy consumption values must not be negative. Found: "
		          << out << ". Line: " << lineCount << ".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}
}

void PintoolInput::ProcessConsumptionValues(std::ifstream& inputFile,
                                            std::string& line,
                                            size_t& lineCount,
                                            std::array<double, ErrorCategory::Size>& outValues) {
	std::string field, value;

	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		RequireNextValidLine(inputFile, line, lineCount, "consumption entry");
		SeparateStringOn(line, lineCount, field, value, ':');
		AssertConsumptionFieldCode(field, ErrorCategoryToConsumptionFieldCode(errorCat), lineCount);
		outValues[errorCat] = ProcessConsumptionEntry(value, lineCount);
	}

#if !ENABLE_PASSIVE_INJECTION
	// Allow profiles containing PassiveConsumption to load when passive injection is disabled.
	const std::streampos savedPos = inputFile.tellg();
	const size_t savedLineCount = lineCount;

	bool consumedPassive = false;
	if (GetNextValidLine(inputFile, line, lineCount)) {
		const size_t colonPos = line.find(':');
		if (colonPos != std::string::npos) {
			consumedPassive = StringHandling::iequals(
				StringHandling::trim(line.substr(0, colonPos)),
				"PassiveConsumption");
		}
	}

	if (!consumedPassive) {
		inputFile.clear();
		inputFile.seekg(savedPos);
		lineCount = savedLineCount;
	}
#endif
}

double PintoolInput::ProcessConsumptionEntry(const std::string& values, const size_t lineCount) {
	CountCharacter(values, lineCount, ';', 1, 1);
	const std::string cleanValue = StringHandling::trim(values.substr(0, values.find(';')));

	double consumptionValue = 0.0;
	ProcessConsumptionValue(cleanValue, lineCount, consumptionValue);
	return consumptionValue;
}

void PintoolInput::SeparateStringOn(const std::string& inputLine,
                                    const size_t lineCount,
                                    std::string& firstPart,
                                    std::string& secondPart,
                                    const char separator) {
	const size_t pos = inputLine.find(separator);
	if (pos == std::string::npos) {
		std::cerr << "ApproxSS Error: malformed configuration. Missing: \"" << separator
		          << "\". Line: " << lineCount << ". Found: \"" << inputLine << "\".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	firstPart  = StringHandling::trim(inputLine.substr(0, pos));
	secondPart = StringHandling::trim(inputLine.substr(pos + 1));
}

bool PintoolInput::GetNextValidLine(std::ifstream& inputFile,
                                    std::string& line,
                                    size_t& lineCount) {
	while (std::getline(inputFile, line)) {
		++lineCount;
		StringHandling::trim(line);

		if (!line.empty() && line[0] != '#') {
			return true;
		}
	}
	return false;
}

void PintoolInput::ProcessInjectorConfiguration(const std::string& configurationFilename) {
	std::ifstream inputFile(configurationFilename);
	if (!inputFile) {
		std::cerr << "ApproxSS Error: Unable to open injector configuration file: \""
		          << configurationFilename << "\".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	std::string line;
	size_t lineCount = 0;
	PendingInjectorConfig pending{};

	while (GetNextValidLine(inputFile, line, lineCount)) {
		if (line.find("ADD_BUFFER") != std::string::npos) {
			if (g_injectorConfigurations.find(pending.id) != g_injectorConfigurations.cend()) {
				std::cout << "ApproxSS Warning: ConfigurationId " << pending.id
				          << " already specified. Discarding duplicate. Line: "
				          << lineCount << ".\n";
			} else {
				std::array<ErrorTypeStore, ErrorCategory::Size> bers{};
				for (size_t cat = 0; cat < ErrorCategory::Size; ++cat) {
					if (pending.rawBers[cat].present) {
						bers[cat] = ProcessBerConfiguration(
							pending.rawBers[cat].rawValue,
							pending.rawBers[cat].lineCount,
							pending.bitDepth);
					}
				}

				g_injectorConfigurations.emplace(
					pending.id,
					std::make_unique<const InjectionConfigurationReference>(
						pending.id,
						pending.bitDepth,
#if LSB_DROPPING
						pending.lsbDropped,
#endif
						std::move(bers)));
			}

			pending = PendingInjectorConfig{};
			continue;
		}

		std::string field, value;
		SeparateStringOn(line, lineCount, field, value, ':');
		pending.hasAnyField = true;

		switch (GetInjectorFieldCode(field)) {
			case InjectorFieldCode::ConfigurationId:
				pending.id = ParseInt64(value, lineCount, "ConfigurationId");
				break;

			case InjectorFieldCode::BitDepth: {
				const int64_t bitDepthValue = ParseInt64(value, lineCount, "BitDepth");
				if (bitDepthValue <= 0) {
					std::cerr << "ApproxSS Error: Bit depth must be greater than 0 bits. Line: "
					          << lineCount << ". Found: " << bitDepthValue << ".\n";
					PIN_ExitProcess(EXIT_FAILURE);
				}
				pending.bitDepth = static_cast<size_t>(bitDepthValue);
				break;
			}

			case InjectorFieldCode::LSBDropped:
#if LSB_DROPPING
			{
				const int64_t lsbDropped = ParseInt64(value, lineCount, "LSBDropped");
				if (lsbDropped < 0) {
					std::cerr << "ApproxSS Error: LSBDropped must be non-negative. Line: "
					          << lineCount << ". Found: " << lsbDropped << ".\n";
					PIN_ExitProcess(EXIT_FAILURE);
				}
				pending.lsbDropped = static_cast<size_t>(lsbDropped);
			}
#else
				std::cout << "ApproxSS Warning: LSB-Dropping value detected, but feature is not "
				             "supported in current compilation. Revise \"compiling-options.h\".\n";
#endif
				break;

			case InjectorFieldCode::ReadBer:
				pending.rawBers[ErrorCategory::Read] = {std::move(value), lineCount, true};
				break;

			case InjectorFieldCode::WriteBer:
				pending.rawBers[ErrorCategory::Write] = {std::move(value), lineCount, true};
				break;

			case InjectorFieldCode::PassiveBer:
#if ENABLE_PASSIVE_INJECTION
				pending.rawBers[ErrorCategory::Passive] = {std::move(value), lineCount, true};
#else
				std::cout << "ApproxSS Warning: Passive injection configuration detected, but not "
				             "supported in current compilation. Revise \"compiling-options.h\".\n";
#endif
				break;

			default:
				std::cerr << "ApproxSS Error: malformed configuration. Unrecognized field: \""
				          << field << "\". Line: " << lineCount << ".\n";
				PIN_ExitProcess(EXIT_FAILURE);
				break;
		}
	}

	if (pending.hasAnyField) {
		std::cout << "ApproxSS Warning: trailing configuration fields ignored (missing ADD_BUFFER).\n";
	}

	std::cout << std::string(50, '#') << '\n'
	          << "BUFFER CONFIGURATIONS:\n";
	bool first = true;
	for (const auto& [_, injectorCfg] : g_injectorConfigurations) {
		if (!first) {
			std::cout << '\n';
		}
		first = false;
		std::cout << injectorCfg->toString("\t");
	}
	std::cout << std::string(50, '#') << std::endl;
}

void PintoolInput::ProcessEnergyProfile(const std::string& profileFilename) {
	if (profileFilename.empty()) {
		std::cout << "ApproxSS Reminder: memory energy consumption profile not informed. "
		             "Energy consumption will not be estimated.\n";
		return;
	}

	std::ifstream inputFile(profileFilename);
	if (!inputFile) {
		std::cerr << "ApproxSS Error: Unable to open memory energy consumption profile: \""
		          << profileFilename << "\".\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	std::string line;
	size_t lineCount = 0;

	while (GetNextValidLine(inputFile, line, lineCount)) {
		std::string field, value;

		SeparateStringOn(line, lineCount, field, value, ':');
		AssertConsumptionFieldCode(field, ConsumptionFieldCode::ConfigurationId, lineCount);
		const int64_t configurationId = ParseInt64(value, lineCount, "ConfigurationId");

		if (g_injectorConfigurations.find(configurationId) == g_injectorConfigurations.cend()) {
			std::cerr << "ApproxSS Error: respective injector configuration not specified. "
			             "Found id: " << configurationId << ". Line: " << lineCount << ".\n";
			PIN_ExitProcess(EXIT_FAILURE);
		}

		bool hasReference = false;
		ConsumptionProfile::ConsumptionTable consumptionValues{};

		RequireNextValidLine(inputFile, line, lineCount, "reference values header");
		const size_t readFieldCode = AssertConsumptionFieldCode(
			line,
			ConsumptionFieldCode::NO_REFERENCE_VALUES | ConsumptionFieldCode::REFERENCE_VALUES,
			lineCount);

		if (readFieldCode == ConsumptionFieldCode::REFERENCE_VALUES) {
			hasReference = true;
			ProcessConsumptionValues(
				inputFile, line, lineCount, consumptionValues[ConsumptionType::Precise]);
		}

		RequireNextValidLine(inputFile, line, lineCount, "approximate values header");
		AssertConsumptionFieldCode(line, ConsumptionFieldCode::APPROXIMATE_VALUES, lineCount);
		ProcessConsumptionValues(inputFile, line, lineCount, consumptionValues[ConsumptionType::Approximate]);

		RequireNextValidLine(inputFile, line, lineCount, "END_PROFILE");
		AssertConsumptionFieldCode(line, ConsumptionFieldCode::END_PROFILE, lineCount);

		auto consumptionProfile = std::make_unique<const ConsumptionProfile>(configurationId, hasReference, consumptionValues);

		const auto [_, inserted] = g_consumptionProfiles.emplace(configurationId, std::move(consumptionProfile));
		if (!inserted) {
			std::cout << "ApproxSS Warning: duplicate energy profile for ConfigurationId "
			          << configurationId << ". Ignoring duplicate. Line: " << lineCount << ".\n";
		}
	}

	for (const auto& [configurationId, _] : g_injectorConfigurations) {
		if (g_consumptionProfiles.find(configurationId) == g_consumptionProfiles.cend()) {
			std::cerr << "ApproxSS Error: injector configuration " << configurationId
			          << " does not have a corresponding energy consumption profile.\n";
			PIN_ExitProcess(EXIT_FAILURE);
		}
	}

	std::cout << std::string(50, '#') << '\n'
	          << "ENERGY CONFIGURATION PROFILES:\n";
	bool first = true;
	for (const auto& [_, consumptionProfile] : g_consumptionProfiles) {
		if (!first) {
			std::cout << '\n';
		}
		first = false;
		std::cout << consumptionProfile->toString("\t");
	}
	std::cout << std::string(50, '#') << '\n';
}