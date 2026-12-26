#ifndef INJECTOR_CONFIGURATION_H
#define INJECTOR_CONFIGURATION_H

#include <array>
#include <cstddef>
#include <cstdint>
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

class InjectionConfigurationBase {
protected:
	const int64_t m_configurationId;
	const size_t m_bitDepth;

#if LSB_DROPPING
	const size_t m_LSBDropped;
#endif

	~InjectionConfigurationBase() = default;

public:
#if LSB_DROPPING
	explicit InjectionConfigurationBase(const int64_t id = 0,
	                                    const size_t bitDepth = 8,
	                                    const size_t lsbDropped = 0);
#else
	explicit InjectionConfigurationBase(int64_t id = 0, size_t bitDepth = 8)
		: m_configurationId(id), m_bitDepth(bitDepth) {}
#endif

	InjectionConfigurationBase(const InjectionConfigurationBase&) = default;
	InjectionConfigurationBase& operator=(const InjectionConfigurationBase&) = delete;

	int64_t GetConfigurationId() const { return m_configurationId; }
	size_t GetBitDepth() const { return m_bitDepth; }

#if LSB_DROPPING
	size_t GetLSBDropped() const { return m_LSBDropped; }
	bool HasLSBDropping() const { return m_LSBDropped != 0; }
#endif

	static constexpr ErrorType GetZeroBerValue() {
#if MULTIPLE_BER_ELEMENT
		return nullptr;
#else
		return 0.0;
#endif
	}

	static constexpr bool HasActiveBER(const double ber) {
		return ber != 0.0;
	}

	static constexpr bool HasActiveBER(double const * const ber) {
		return ber != nullptr;
	}
};

class InjectionConfigurationReference : public InjectionConfigurationBase {
private:
	const std::array<ErrorTypeStore, ErrorCategory::Size> m_bers;

public:
#if LSB_DROPPING
	InjectionConfigurationReference(
		const int64_t id,
		const size_t bitDepth,
		const size_t lsbDropped,
		std::array<ErrorTypeStore, ErrorCategory::Size> bers = {})
		: InjectionConfigurationBase(id, bitDepth, lsbDropped),
		  m_bers(std::move(bers)) {}
#else
	InjectionConfigurationReference(
		const int64_t id,
		const size_t bitDepth,
		std::array<ErrorTypeStore, ErrorCategory::Size> bers = {})
		: InjectionConfigurationBase(id, bitDepth),
		  m_bers(std::move(bers)) {}
#endif

	InjectionConfigurationReference(const InjectionConfigurationReference&) = delete;
	InjectionConfigurationReference& operator=(const InjectionConfigurationReference&) = delete;
	InjectionConfigurationReference(InjectionConfigurationReference&&) = delete;
	InjectionConfigurationReference& operator=(InjectionConfigurationReference&&) = delete;

	std::string BerToString(const std::unique_ptr<double[]>& ber) const;
	std::string BerToString(const double ber) const;
	std::string toString(const std::string& lineStart = "") const;

	ErrorType GetBer(const size_t errorCat) const {
#if MULTIPLE_BER_ELEMENT
		return m_bers[errorCat].get();
#else
		return m_bers[errorCat];
#endif
	}
};

class InjectionConfigurationLocal : public InjectionConfigurationBase {
private:
	const InjectionConfigurationReference& m_reference;
	const std::array<ErrorType, ErrorCategory::Size> m_bers;
	const std::array<bool, ErrorCategory::Size> m_isInjectable;

	static std::array<ErrorType, ErrorCategory::Size> ExtractBers(const InjectionConfigurationReference& reference);
	static std::array<bool, ErrorCategory::Size> ComputeInjectability(const InjectionConfigurationReference& reference);

public:
	explicit InjectionConfigurationLocal(const InjectionConfigurationReference& reference);

	InjectionConfigurationLocal(const InjectionConfigurationLocal&) = default;
	InjectionConfigurationLocal& operator=(const InjectionConfigurationLocal&) = delete;

	bool isInjectable(const size_t errorCat) const { return m_isInjectable[errorCat]; }
	ErrorType GetBer(const size_t errorCat) const { return m_bers[errorCat]; }

	const InjectionConfigurationReference& GetReferenceConfiguration() const {
		return m_reference;
	}
};

using InjectorConfigurationMap = std::map<int64_t, std::unique_ptr<const InjectionConfigurationReference>>;
extern InjectorConfigurationMap g_injectorConfigurations;

#endif /* INJECTOR_CONFIGURATION_H */