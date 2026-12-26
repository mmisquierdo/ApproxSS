#include "injector-configuration.h"

#include <cstdlib>
#include <iostream>

#if LSB_DROPPING
InjectionConfigurationBase::InjectionConfigurationBase(
	int64_t id, size_t bitDepth, size_t lsbDropped)
	: m_configurationId(id),
	  m_bitDepth(bitDepth),
	  m_LSBDropped(lsbDropped) {
	if (m_LSBDropped >= BYTE_SIZE) {
		std::cerr << "ApproxSS Error: LSB-Dropping " << BYTE_SIZE
		          << " or more bits is unsupported.\n";
		PIN_ExitProcess(EXIT_FAILURE);
	}

	if (m_LSBDropped >= m_bitDepth) {
		std::cerr << "ApproxSS Warning: LSB-Dropping (" << m_LSBDropped
		          << " bits) is greater than or equal to BitDepth ("
		          << m_bitDepth << " bits).\n";
	}
}
#endif

/////////////////////////////////////////////////////////////////////////
//                  InjectionConfigurationReference
/////////////////////////////////////////////////////////////////////////

std::string InjectionConfigurationReference::BerToString(const std::unique_ptr<double[]>& ber) const {
	if (!ber || m_bitDepth == 0) {
		return std::to_string(0.0) + ";";
	}

	std::string s;
	for (size_t i = 0; i < m_bitDepth; ++i) {
		if (i > 0) {
			s += ", ";
		}
		s += std::to_string(ber[i]);
	}
	return s + ";";
}

std::string InjectionConfigurationReference::BerToString(const double ber) const {
	return std::to_string(ber) + ";";
}

std::string InjectionConfigurationReference::toString(const std::string& lineStart) const {
	std::string s;
	s += lineStart + "ConfigurationId: " + std::to_string(m_configurationId) + "\n";
	s += lineStart + "BitDepth: " + std::to_string(m_bitDepth) + "\n";

#if LSB_DROPPING
	s += lineStart + "LSBDropped: " + std::to_string(m_LSBDropped) + "\n";
#endif

	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		s += lineStart + ErrorCategoryNames[errorCat] + "Ber: "
		     + BerToString(m_bers[errorCat]) + "\n";
	}

	return s;
}

/////////////////////////////////////////////////////////////////////////
//                  InjectionConfigurationLocal
/////////////////////////////////////////////////////////////////////////

std::array<ErrorType, ErrorCategory::Size> InjectionConfigurationLocal::ExtractBers(const InjectionConfigurationReference& reference) {
	std::array<ErrorType, ErrorCategory::Size> bers{};
	for (size_t i = 0; i < ErrorCategory::Size; ++i) {
		bers[i] = reference.GetBer(i);
	}
	return bers;
}

std::array<bool, ErrorCategory::Size> InjectionConfigurationLocal::ComputeInjectability(const InjectionConfigurationReference& reference) {
	std::array<bool, ErrorCategory::Size> injectable{};
	for (size_t i = 0; i < ErrorCategory::Size; ++i) {
#if ENABLE_PASSIVE_INJECTION
		bool active = HasActiveBER(reference.GetBer(i)) &&
		              (i != ErrorCategory::Passive || reference.GetBerCount(i) <= 1);
#else
		bool active = HasActiveBER(reference.GetBer(i));
#endif

#if LSB_DROPPING
		active = active || reference.HasLSBDropping();
#endif
		injectable[i] = active;
	}
	return injectable;
}

InjectionConfigurationLocal::InjectionConfigurationLocal(
	const InjectionConfigurationReference& reference)
	: InjectionConfigurationBase(reference),
	  m_reference(reference),
	  m_bers(ExtractBers(reference)),
	  m_isInjectable(ComputeInjectability(reference)) {}