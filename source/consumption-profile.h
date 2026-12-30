#ifndef CONSUMPTION_PROFILE_H
#define CONSUMPTION_PROFILE_H

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>

#include "compiling-options.h"

struct ConsumptionType {
	static constexpr size_t Precise     = 0;
	static constexpr size_t Approximate = 1;
	static constexpr size_t Size        = 2;
};

inline constexpr std::array<std::string_view, ConsumptionType::Size> ConsumptionTypeNames{
	"Precise",
	"Approximate",
};

class ConsumptionProfile {
	public:
		using ConsumptionTable = std::array<std::array<double, ErrorCategory::Size>, ConsumptionType::Size>;

	private:
		const int64_t m_configurationId;
		const bool m_hasReferenceValues;
		const ConsumptionTable m_consumptionValues;

		void AppendConsumptionValues(std::string& s,
									std::string_view lineStart,
									const size_t consumptionType) const;

	public:
		ConsumptionProfile(	const int64_t configurationId,
							const bool hasReferenceValues,
							const ConsumptionTable& consumptionValues = {})
			: m_configurationId(configurationId),
			m_hasReferenceValues(hasReferenceValues),
			m_consumptionValues(consumptionValues) {}

		ConsumptionProfile(const ConsumptionProfile&) = default;
		ConsumptionProfile& operator=(const ConsumptionProfile&) = delete;

		int64_t GetConfigurationId() const { return m_configurationId; }
		bool HasReferenceValues() const { return m_hasReferenceValues; }

		double GetConsumptionValue(const size_t consumptionType,const  size_t errorCat) const {
			return m_consumptionValues[consumptionType][errorCat];
		}

		double EstimateEnergyConsumption(const size_t softwareProcessedBytes,
										const size_t bitDepth,
										const size_t dataSizeInBytes,
										const size_t consumptionTypeIndex,
										const size_t errorCat) const {
			assert(dataSizeInBytes > 0);
			const double proposedProcessedBytes = (static_cast<double>(softwareProcessedBytes) * static_cast<double>(bitDepth)) /
				(static_cast<double>(dataSizeInBytes) * static_cast<double>(BYTE_SIZE));
			return proposedProcessedBytes * m_consumptionValues[consumptionTypeIndex][errorCat];
		}

		std::string toString(std::string_view lineStart = "") const;

		#if ENABLE_PASSIVE_INJECTION
			double EstimatePassiveEnergyConsumption(const size_t bufferSizeInBytes,
													const size_t bitDepth,
													const size_t dataSizeInBytes,
													const uint64_t elapsedTime,
													const size_t consumptionTypeIndex) const {
				assert(dataSizeInBytes > 0);
				if (elapsedTime == 0) {
					return 0.0;
				}
				const double proposedBufferBytes =
					(static_cast<double>(bufferSizeInBytes) * static_cast<double>(bitDepth)) /
					(static_cast<double>(dataSizeInBytes) * static_cast<double>(BYTE_SIZE));
				return proposedBufferBytes * static_cast<double>(elapsedTime) *
					m_consumptionValues[consumptionTypeIndex][ErrorCategory::Passive];
			}
		#endif
};

using ConsumptionProfileMap = std::map<int64_t, std::unique_ptr<const ConsumptionProfile>>;
extern ConsumptionProfileMap g_consumptionProfiles;

#endif /* CONSUMPTION_PROFILE_H */