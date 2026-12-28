#include "precise-buffer.h"
#include "target-instrumentation.h"


PreciseBuffer::~PreciseBuffer() {
    TrackingBuffer::~TrackingBuffer();
}

PreciseBuffer::PreciseBuffer(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes, const InjectionConfigurationReference& injectorCfg) : 
	TrackingBuffer<true>(start_address, end_address, id, creationPeriod, dataSizeInBytes, injectorCfg.GetBitDepth(), injectorCfg.GetConfigurationId()),	
    m_configurationId(injectorCfg.GetConfigurationId()),
    m_bitDepth(injectorCfg.GetBitDepth()) {}

int64_t PreciseBuffer::GetConfigurationId() const {
    return this->m_configurationId;
}

size_t PreciseBuffer::GetBitDepth() const {
    return this->m_bitDepth;
}

bool PreciseBuffer::RetireBuffer(const bool giveAwayRecords) {
    if (this->m_isActive >= 1) { //if there's at least one thread using it...
		this->m_isActive--;

		if (this->m_isActive == 0) { //failsafe against repeated retirements
			//this->StoreCurrentPeriodLog(); unnecessary with the way that ResetOrRestore and WriteLogs work
			return true;
		} else {
			return false;
		}
	} else {
		return true;
	}
}

void PreciseBuffer::ReactivateBuffer(const int64_t creationPeriod) {
	if (this->m_isActive == 0) {
		TrackingBuffer<true>::ReactivateBuffer(creationPeriod);
	}

	this->m_isActive++;
}

const InjectionConfigurationReference& PreciseBuffer::GetInjectionConfigurationReference() const {
    const auto it = g_injectorConfigurations.find(this->GetConfigurationId()); //WARNING: this also may crash the tool, but it should have crashed before

	return *(it->second.get());
}

void PreciseBuffer::HandleMemoryWriteSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
	this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, accessSize);
}

void PreciseBuffer::HandleMemoryWriteSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
	this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, accessSize);
}

void PreciseBuffer::HandleMemoryWriteScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
	this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Write, this->m_dataSizeInBytes * memOpInfo->NumOfElements());
}

void PreciseBuffer::HandleMemoryReadSIMD(const ADDRINT initialAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    #if ENABLE_READ_THEN_STATS
        ++g_readStats.simdPrecise;
    #endif
    this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, accessSize);
    #if ENABLE_FAST_READ_SKIP
        if (!FastReadSkip::HasArmedSlot(this)) {
            this->TryArmFastReadSkip(isThreadInjectionEnabled);
        }
    #endif
}

void PreciseBuffer::HandleMemoryReadSingleElementSafe(const ADDRINT accessedAddress, const uint32_t accessSize, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
    #if ENABLE_READ_THEN_STATS
        ++g_readStats.scalarPrecise;
    #endif
    this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, accessSize);
    #if ENABLE_FAST_READ_SKIP
        if (!FastReadSkip::HasArmedSlot(this)) {
            this->TryArmFastReadSkip(isThreadInjectionEnabled);
        }
    #endif
}

void PreciseBuffer::HandleMemoryReadScattered(IMULTI_ELEMENT_OPERAND const * const memOpInfo, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) {
	this->m_periodLog.IncreaseAccess(false IF_COMMA_PIN_LOCKED(isBufferInThread), AccessTypes::Read, this->m_dataSizeInBytes * memOpInfo->NumOfElements());
}

#if ENABLE_FAST_READ_SKIP
	void PreciseBuffer::TryArmFastReadSkip(const bool /*isThreadInjectionEnabled*/) {
		const ADDRINT bufBase = this->initial(); 
		const ADDRINT bufSpan = this->final() - bufBase;
		/*if (bufSpan == 0) { // already checked inside Arm
			return;
		}*/
		FastReadSkip::ArmSlot(this, bufBase, bufSpan, 1ULL << 30, 0, true);
	}
#endif