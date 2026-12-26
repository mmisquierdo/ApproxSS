#include "approximate-buffer.h"

//WAS LOCKED
ApproximateBuffer::ApproximateBuffer(const ADDRINT start_address, const ADDRINT end_address, const int64_t id, const int64_t creationPeriod, const size_t dataSizeInBytes, const InjectionConfigurationReference& injectorCfg) : 
	TrackingBuffer<false>(start_address, end_address, id, creationPeriod, dataSizeInBytes, injectorCfg.GetBitDepth(), injectorCfg.GetConfigurationId()),	

	m_minimumReadBackupSize(static_cast<size_t>(std::ceil(static_cast<double>(injectorCfg.GetBitDepth()) / static_cast<double>(BYTE_SIZE)))),

	m_faultInjector(injectorCfg)
{
	ApproximateBuffer::InitializeRecordsAndBackups(creationPeriod);
}

//MUST LOCK
void ApproximateBuffer::InitializeRecordsAndBackups(const int64_t period) {}

//MUST LOCK
void ApproximateBuffer::GiveAwayRecordsAndBackups(const bool giveAwayRecords) {}

int64_t ApproximateBuffer::GetConfigurationId() const {
	return this->m_faultInjector.GetConfigurationId();
}

//WAS LOCKED
ApproximateBuffer::~ApproximateBuffer() {
	TrackingBuffer<false>::~TrackingBuffer();
	//this->CleanLogs();
}

//MUST LOCK
//AND m_isActive MUST BE CHECKED
void ApproximateBuffer::ReactivateBuffer(const int64_t creationPeriod) {
	ApproximateBuffer::InitializeRecordsAndBackups(creationPeriod);

	//this->m_creationPeriod = creationPeriod;

	TrackingBuffer<false>::ReactivateBuffer(creationPeriod);
}

size_t ApproximateBuffer::GetBitDepth() const {
	return this->m_faultInjector.GetBitDepth();
}

//WAS LOCKED
void ApproximateBuffer::NextPeriod(const int64_t period) {
	TrackingBuffer<false>::NextPeriod(period);
}

int64_t ApproximateBuffer::GetCurrentPassiveBerMarker() const {
	return g_currentPeriod;
}

size_t ApproximateBuffer::GetTotalNecessaryReadBackupSize() const {
	return this->GetNumberOfElements() * this->m_minimumReadBackupSize;
}

//MUST LOCK
bool ApproximateBuffer::GetShouldInject(const size_t errorCat, const bool isThreadInjectionEnabled IF_COMMA_PIN_LOCKED(const bool isBufferInThread)) const {
	return isThreadInjectionEnabled IF_PIN_LOCKED(&& isBufferInThread) && this->m_faultInjector.isInjectable(errorCat); 
}

const InjectionConfigurationReference& ApproximateBuffer::GetInjectionConfigurationReference() const {
	return this->m_faultInjector.GetReferenceConfiguration();
}

#endif