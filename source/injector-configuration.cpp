#include "injector-configuration.h"

ErrorType InjectionConfigurationBase::GetZeroBerValue() {
	#if DISTANCE_BASED_FAULT_INJECTOR
		return {0, 0};
	#else
		#if MULTIPLE_BER_ELEMENT
			return nullptr;
		#else
			return 0;
		#endif
	#endif
}

InjectionConfigurationBase::InjectionConfigurationBase(const InjectionConfigurationReference& other) {
	this->m_configurationId = other.GetConfigurationId();
	this->m_bitDepth = other.GetBitDepth();

	#if LSB_DROPPING
		this->m_LSBDropped = other.GetLSBDropped();
	#endif
}

InjectionConfigurationBase::InjectionConfigurationBase(const InjectionConfigurationBase& other) {
	this->m_configurationId = other.GetConfigurationId();
	this->m_bitDepth = other.GetBitDepth();

	#if LSB_DROPPING
		this->m_LSBDropped = other.GetLSBDropped();
	#endif
}

InjectionConfigurationBase::InjectionConfigurationBase() {
	this->m_configurationId = 0;
	this->m_bitDepth = 8;

	#if LSB_DROPPING
		this->m_LSBDropped = 0;
	#endif
}

int64_t InjectionConfigurationBase::GetConfigurationId() const {
	return this->m_configurationId;
}

size_t InjectionConfigurationBase::GetBitDepth() const {
	return this->m_bitDepth;
}

#if LSB_DROPPING
	size_t InjectionConfigurationBase::GetLSBDropped() const {
		return this->m_LSBDropped;
	}

	void InjectionConfigurationBase::SetLSBDropped(const size_t lsbDropped) {
		if (lsbDropped >= BYTE_SIZE) {
			std::cerr << "ApproxSS Error: LSB-Dropping more than 8 bits is unsupported."  << std::endl;
			PIN_ExitProcess(EXIT_FAILURE);
		}

		if (lsbDropped >= this->GetBitDepth()) {
			std::cerr << "ApproxSS Warning: LSB-Dropping (" << lsbDropped << " bits) more than the set BitDepth (" << this->GetBitDepth() << " bits)." << std::endl;
		}

		this->m_LSBDropped = lsbDropped;
	}

	bool InjectionConfigurationBase::HasLSBDropping() const {
		return this->GetLSBDropped() != 0;
	}
#endif

void InjectionConfigurationBase::SetBitDepth(const size_t bitDepth) {
	this->m_bitDepth = bitDepth;
}

void InjectionConfigurationBase::SetConfigurationId(const int64_t id) {
	this->m_configurationId = id;
}

bool InjectionConfigurationBase::HasActiveBER(const std::pair<double, double>& ber) {
	return !(ber.first == 0 && ber.second == 0);
}

bool InjectionConfigurationBase::HasActiveBER(const double ber) {
	return ber != 0;
}

bool InjectionConfigurationBase::HasActiveBER(double const * const ber) {
	return ber != nullptr;
}

/////////////////////////////////////////////////////////////////////////
//					InjectionConfigurationReference
/////////////////////////////////////////////////////////////////////////

InjectionConfigurationReference::InjectionConfigurationReference() : InjectionConfigurationBase() { //eu realmente preciso disso?
	for (size_t i = 0; i < ErrorCategory::Size; ++i) {
		#if MULTIPLE_BER_ELEMENT
			this->m_bers[i] = ErrorTypeStore(InjectionConfigurationBase::GetZeroBerValue());
		#else	
			this->m_bers[i] = InjectionConfigurationBase::GetZeroBerValue();
		#endif
	}
}

std::string InjectionConfigurationReference::BerToString(const std::unique_ptr<double[]>& ber) const {
	std::string s;
	if (ber.get()) {
		for (size_t i = 0; i < (this->GetBitDepth() - 1); ++i) {
			s += std::to_string(ber[i]) + ", ";
		}
		s += std::to_string(ber[this->GetBitDepth()-1]);
	} else {
		return s += std::to_string(0.0);
	}
	return (s + ';'); 
}

std::string InjectionConfigurationReference::BerToString(const std::pair<double, double>& ber) const {
	return std::to_string(ber.first) + " " + std::to_string(ber.second) + ";"; 
}

std::string InjectionConfigurationReference::BerToString(const double ber) const {
	return std::to_string(ber) + ";"; 
}

std::string InjectionConfigurationReference::BerToString(const MultiBer& ber) const {
	std::stringstream s;
	for (size_t i = 0; i < ber.count; ++i) {
		s << " " << InjectionConfigurationReference::BerToString(ber.values[i]);
	}

	return s.str();
}

std::string InjectionConfigurationReference::toString(const std::string& lineStart /*= ""*/) const {
	std::string s = "";
	s += lineStart + "ConfigurationId: "	+ std::to_string(this->GetConfigurationId())	+ "\n";
	s += lineStart + "BitDepth: "			+ std::to_string(this->GetBitDepth())			+ "\n";

	#if LSB_DROPPING
		s += lineStart + "LSBDropped: "		+ std::to_string(this->GetLSBDropped())			+ "\n";
	#endif

	for (size_t errorCat = 0; errorCat < ErrorCategory::Size; ++errorCat) {
		s += lineStart + ErrorCategoryNames[errorCat] + "Ber: "
			+ InjectionConfigurationReference::BerToString(this->m_bers[errorCat])
			+ "\n";
	}

	return s;
}

ErrorType InjectionConfigurationReference::GetBer(const size_t errorCat) const {
	const auto& ber = this->m_bers[errorCat];
	#if MULTIPLE_BER_ELEMENT
		return ber.get();
	#else
		return ber;
	#endif
}

void InjectionConfigurationReference::SetBer(const size_t errorCat, ErrorTypeStore& ber) {
	#if MULTIPLE_BER_ELEMENT
		this->m_bers[errorCat] = ErrorTypeStore(ber.release());
	#else
		this->m_bers[errorCat] = ber;
	#endif
}

/////////////////////////////////////////////////////////////////////////
//					InjectionConfigurationLocal
/////////////////////////////////////////////////////////////////////////

InjectionConfigurationLocal::InjectionConfigurationLocal(const InjectionConfigurationReference& reference) /*: InjectionConfigurationBase(reference)*/ {
	this->m_configurationId = reference.GetConfigurationId(); //TODO: fix this shit! for some reason it would only call the InjectionConfigurationBase default constructor, why?????
	this->m_bitDepth = reference.GetBitDepth();

	#if LSB_DROPPING
		this->m_LSBDropped = reference.GetLSBDropped();
	#endif
	
	for (size_t i = 0; i < ErrorCategory::Size; ++i) {
		this->m_bers[i] = reference.GetBer(i);
		this->ReviseInjectability(i);
	}
}

void InjectionConfigurationLocal::ReviseInjectability(const size_t errorCat) {
	#if ENABLE_PASSIVE_INJECTION
		//this->m_isInjectable[errorCat] = (this->HasActiveBER(this->GetBer(errorCat)) && errorCat != ErrorCategory::Passive) || (this->HasActiveBER(this->GetBer(errorCat)) && errorCat == ErrorCategory::Passive && this->GetBerCount(errorCat) <= 1);
		this->m_isInjectable[errorCat] = this->HasActiveBER(this->GetBer(errorCat)) && (errorCat != ErrorCategory::Passive || this->GetBerCount(errorCat) <= 1);
	#else
		this->m_isInjectable[errorCat] = this->HasActiveBER(this->GetBer(errorCat));
	#endif

	#if LSB_DROPPING
		this->m_isInjectable[errorCat] = this->m_isInjectable[errorCat] || this->HasLSBDropping();
	#endif
}

bool InjectionConfigurationLocal::isInjectable(const size_t errorCat) const {
	return this->m_isInjectable[errorCat];
}

ErrorType InjectionConfigurationLocal::GetBer(const size_t errorCat) const {
	return this->m_bers[errorCat];
}

const InjectionConfigurationReference& InjectionConfigurationLocal::GetReferenceConfiguration() const {
	const auto it = g_injectorConfigurations.find(this->GetConfigurationId()); //WARNING: this also may crash the tool, but it should have crashed before

	return *(it->second.get());
}

#if OVERCHARGE_BER
	double InjectionConfigurationLocal::GetBer(const size_t errorCat, uint64_t pastIndex, const uint64_t currentIndex) const {
		const uint64_t markerDif = currentIndex - pastIndex;
		return this->GetBer(errorCat) * static_cast<double>(markerDif);
	}
#endif