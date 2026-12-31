#ifndef INJECTOR_CONFIGURATION_H
#define INJECTOR_CONFIGURATION_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "compiling-options.h"
#include "pin.H"

extern int64_t g_currentPeriod;

#if MULTIPLE_BER_ELEMENT
	using ErrorType = const double*;
	using ErrorTypeStore = std::unique_ptr<double[]>;
#else
	using ErrorType = double;
	using ErrorTypeStore = double;
#endif

namespace InjectionSampling {

#if MULTIPLE_BER_ELEMENT
	enum class SkipMode : uint8_t {
		AllDeterministic        = 0, // Every bit has ber[k] <= 0.0 or ber[k] >= 1.0 (or no active BER)
		GeometricSkipNoAlways   = 1, // Low p_any (< 0.25) AND alwaysFlipMask == 0
		GeometricSkipWithAlways = 2, // Low p_any (< 0.25) AND alwaysFlipMask != 0
		DirectPerBit            = 3  // High p_any (>= 0.25): fast xoshiro256++ per-bit loop
	};

	// Immutable per-category sampling plan built once in InjectionConfigurationReference
	struct BerPlan {
		static constexpr size_t  kMaxAliasBuckets  = 128; // >= 64 bits + 1 multi-bit sentinel
		static constexpr uint8_t kMultiBitSentinel = 0xFFu;

		struct AliasBucket {
			uint64_t prob = 0;
			uint8_t  bitA = 0;
			uint8_t  bitB = 0;
		};

		// Hot fields (touched on fault hits)
		uint64_t alwaysFlipMask    = 0;
		uint64_t activeRandomMask  = 0;
		uint64_t singleActiveMask  = 0;   // non-zero iff exactly 1 active random bit
		double   negInvLogSurvival = 0.0; // -1.0 / sum(log1p(-ber[k])) > 0
		uint32_t aliasMask         = 0;
		uint8_t  aliasShift        = 1;
		SkipMode mode              = SkipMode::AllDeterministic;
		bool     hasActiveBer      = false;
		bool     canFastBatch      = false; // !hasLSBDropping && bitDepth in [1,64] && GeometricSkipNoAlways

		std::array<AliasBucket, kMaxAliasBuckets> alias{};

		// Cold fields (multi-bit >= 2 fallback and DirectPerBit)
		std::array<double, 64> berValues{};
		std::array<double, 64> condProb1{}; // P(bit k flips | >=1 flip in [k, bitDepth))
		std::array<double, 64> condProb2{}; // P(bit k flips | >=2 flips in [k, bitDepth))
	};

	using InjectionPlan = BerPlan;

	// Builds a BerPlan for ber[countStart .. bitDepth). Shared by config init and passive elapsedTime scaling.
	BerPlan BuildBerPlan(const double* ber,
	                     size_t bitDepth,
	                     size_t countStart,
	                     bool hasLSBDropping) noexcept;
#else
	struct UniformPlan {
		double   ber               = 0.0;
		double   negInvLogSurvival = 0.0; // -1.0 / std::log1p(-ber) > 0
		uint64_t berThreshold      = 0;   // exact floor(ber * 2^64) for high BER
		bool     hasActiveBer      = false;
		bool     useGeometric      = false;
		bool     canFastBatch      = false; // !hasLSBDropping && bitDepth in [1,64] && useGeometric
	};

	using InjectionPlan = UniformPlan;
#endif

} // namespace InjectionSampling

class InjectionConfigurationBase {
protected:
	const int64_t m_configurationId;
	const size_t  m_bitDepth;
	const uint8_t m_bitDepthShift; // log2(m_bitDepth) for power-of-2 in [1, 64], else 0xFF

#if LSB_DROPPING
	const size_t  m_LSBDropped;
	const uint8_t m_lsbDropMask;
#endif

	static constexpr uint8_t ComputeBitDepthShift(const size_t bitDepth) noexcept {
		if (bitDepth == 0 || bitDepth > 64 || (bitDepth & (bitDepth - 1)) != 0) {
			return 0xFFu;
		}
		return static_cast<uint8_t>(__builtin_ctzll(static_cast<unsigned long long>(bitDepth)));
	}

	~InjectionConfigurationBase() = default;

public:
#if LSB_DROPPING
	explicit InjectionConfigurationBase(const int64_t id = 0,
	                                    const size_t bitDepth = 8,
	                                    const size_t lsbDropped = 0);
#else
	explicit InjectionConfigurationBase(const int64_t id = 0, const size_t bitDepth = 8)
		: m_configurationId(id),
		  m_bitDepth(bitDepth),
		  m_bitDepthShift(ComputeBitDepthShift(bitDepth)) {}
#endif

	InjectionConfigurationBase(const InjectionConfigurationBase&) = default;
	InjectionConfigurationBase& operator=(const InjectionConfigurationBase&) = delete;

	int64_t GetConfigurationId() const noexcept { return m_configurationId; }
	size_t  GetBitDepth() const noexcept { return m_bitDepth; }
	uint8_t GetBitDepthShift() const noexcept { return m_bitDepthShift; }

#if LSB_DROPPING
	size_t  GetLSBDropped() const noexcept { return m_LSBDropped; }
	bool    HasLSBDropping() const noexcept { return m_LSBDropped != 0; }
	uint8_t GetLSBDropMask() const noexcept { return m_lsbDropMask; }
#endif

	static constexpr ErrorType GetZeroBerValue() noexcept {
#if MULTIPLE_BER_ELEMENT
		return nullptr;
#else
		return 0.0;
#endif
	}

	static constexpr bool HasActiveBER(const double ber) noexcept {
		return ber != 0.0;
	}

	static constexpr bool HasActiveBER(double const* const ber) noexcept {
		return ber != nullptr;
	}
};

class InjectionConfigurationReference : public InjectionConfigurationBase {
private:
	// Declaration order matters: m_bers must precede m_isInjectable, m_plans, and m_bufferMode
	const std::array<ErrorTypeStore, ErrorCategory::Size> m_bers;
	const std::array<bool, ErrorCategory::Size> m_isInjectable;
	const std::array<InjectionSampling::InjectionPlan, ErrorCategory::Size> m_plans;
	const BufferMode m_bufferMode;

	std::array<bool, ErrorCategory::Size> ComputeInjectability() const noexcept;
	std::array<InjectionSampling::InjectionPlan, ErrorCategory::Size> BuildPlans() const noexcept;
	BufferMode ComputeBufferMode() const noexcept;

public:
#if LSB_DROPPING
	InjectionConfigurationReference(
		const int64_t id,
		const size_t bitDepth,
		const size_t lsbDropped,
		std::array<ErrorTypeStore, ErrorCategory::Size> bers = {})
		: InjectionConfigurationBase(id, bitDepth, lsbDropped),
		  m_bers(std::move(bers)),
		  m_isInjectable(ComputeInjectability()),
		  m_plans(BuildPlans()),
		  m_bufferMode(ComputeBufferMode()) {}
#else
	InjectionConfigurationReference(
		const int64_t id,
		const size_t bitDepth,
		std::array<ErrorTypeStore, ErrorCategory::Size> bers = {})
		: InjectionConfigurationBase(id, bitDepth),
		  m_bers(std::move(bers)),
		  m_isInjectable(ComputeInjectability()),
		  m_plans(BuildPlans()),
		  m_bufferMode(ComputeBufferMode()) {}
#endif

	InjectionConfigurationReference(const InjectionConfigurationReference&) = delete;
	InjectionConfigurationReference& operator=(const InjectionConfigurationReference&) = delete;
	InjectionConfigurationReference(InjectionConfigurationReference&&) = delete;
	InjectionConfigurationReference& operator=(InjectionConfigurationReference&&) = delete;

	std::string BerToString(const std::unique_ptr<double[]>& ber) const;
	std::string BerToString(const double ber) const;
	std::string toString(const std::string& lineStart = "") const;

	ErrorType GetBer(const size_t errorCat) const noexcept {
#if MULTIPLE_BER_ELEMENT
		return m_bers[errorCat].get();
#else
		return m_bers[errorCat];
#endif
	}

	bool isInjectable(const size_t errorCat) const noexcept {
		return m_isInjectable[errorCat];
	}

	const std::array<bool, ErrorCategory::Size>& GetInjectability() const noexcept {
		return m_isInjectable;
	}

	const InjectionSampling::InjectionPlan& GetPlan(const size_t errorCat) const noexcept {
		return m_plans[errorCat];
	}

	const std::array<InjectionSampling::InjectionPlan, ErrorCategory::Size>& GetPlans() const noexcept {
		return m_plans;
	}

	BufferMode GetBufferMode() const noexcept {
		return m_bufferMode;
	}
};

class InjectionConfigurationLocal : public InjectionConfigurationBase {
private:
	const InjectionConfigurationReference& m_reference;
	const std::array<bool, ErrorCategory::Size> m_isInjectable;
public:
	explicit InjectionConfigurationLocal(const InjectionConfigurationReference& reference);

	InjectionConfigurationLocal(const InjectionConfigurationLocal&) = default;
	InjectionConfigurationLocal& operator=(const InjectionConfigurationLocal&) = delete;

	bool isInjectable(const size_t errorCat) const noexcept { return m_isInjectable[errorCat]; }
	ErrorType GetBer(const size_t errorCat) const noexcept { return m_reference.GetBer(errorCat); }

	const InjectionSampling::InjectionPlan& GetPlan(const size_t errorCat) const noexcept {
		return m_reference.GetPlan(errorCat);
	}

	const std::array<InjectionSampling::InjectionPlan, ErrorCategory::Size>& GetPlans() const noexcept {
		return m_reference.GetPlans();
	}

	BufferMode GetBufferMode() const noexcept {
		return m_reference.GetBufferMode();
	}

	const InjectionConfigurationReference& GetReferenceConfiguration() const noexcept {
		return m_reference;
	}
};

using InjectorConfigurationMap = std::map<int64_t, std::unique_ptr<const InjectionConfigurationReference>>;
extern InjectorConfigurationMap g_injectorConfigurations;

#endif /* INJECTOR_CONFIGURATION_H */