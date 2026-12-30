#include "thread-control.h"
#include <iostream>

ThreadControl::ThreadControl(const THREADID threadId) : m_threadId(threadId) {
    this->m_level = 0;
    this->m_injectionEnabled = true;

    #if MULTIPLE_ACTIVE_BUFFERS
        //this->m_activeBuffers();
    #else
        this->m_activeBuffer = nullptr;
    #endif
}

ThreadControl::~ThreadControl() {
    #if MULTIPLE_ACTIVE_BUFFERS
        for (ActiveBuffers::const_iterator it = this->m_activeBuffers.cbegin(); it != this->m_activeBuffers.cend(); ) { 
            #if VECTOR_LOOKUP
                BufferInterface& approxBuffer = *(it->buffer);
            #else
                BufferInterface& approxBuffer = *(it->second);
            #endif
            approxBuffer.RetireBuffer(false);
            it = this->m_activeBuffers.erase(it);
        }
    #else
        if (this->m_activeBuffer != nullptr) {
            this->m_activeBuffer->RetireBuffer(false);
            this->m_activeBuffer = nullptr;
        }
    #endif
}

bool ThreadControl::isThreadInjectionEnabled() const {
    return this->m_level && m_injectionEnabled;
}

bool ThreadControl::HasActiveBuffer() const {
    return 
    #if MULTIPLE_ACTIVE_BUFFERS
        (!this->m_activeBuffers.empty())
    #else
        (this->m_activeBuffer)
    #endif
    ;
}

bool ThreadControl::IsPresent(const ADDRINT address) const {
    #if MULTIPLE_ACTIVE_BUFFERS
        #if VECTOR_LOOKUP
            for (const ActiveBufferEntry& entry : this->m_activeBuffers) {
                if (entry.range.Contains(address)) {
                    return true;
                }
            }
        #else
            const ActiveBuffers::const_iterator it =  this->m_activeBuffers.find(address);
            if (it != this->m_activeBuffers.cend()) {
                return true;
            }
        #endif
    #else
        if (this->m_activeBuffer != nullptr && this->m_activeBuffer->DoesIntersectWith(address)) {
            return true;
        }
    #endif
    return false;
}

uint64_t ThreadControl::HowManyActiveBuffers() const {
    #if MULTIPLE_ACTIVE_BUFFERS
        return this->m_activeBuffers.size();
    #else
        return this->m_activeBuffer ? 1 : 0;
    #endif
}

void ThreadControl::PrintStillActiveBuffers() const {
    #if MULTIPLE_ACTIVE_BUFFERS
        std::cout << "Still active buffer(s): ";
        std::cout << "\tIds: ";
        for (auto const& [range, buffer] : this->m_activeBuffers) {
            std::cout << '(' <<  buffer->GetBufferId() << ", " << buffer->GetConfigurationId() << "); ";
        }
        std::cout << std::endl;
    #else
        if (this->m_activeBuffer) {
            std::cout << '(' <<  this->m_activeBuffer->GetBufferId() << ", " << this->m_activeBuffer->GetConfigurationId() << "); ";
        }
    #endif
}

#if ENABLE_PASSIVE_INJECTION
    size_t ThreadControl::HowManyPassiveBuffers() const noexcept {
		return this->m_passiveBuffers.size();
	}

	bool ThreadControl::HasPassiveBuffer() const noexcept {
		return !this->m_passiveBuffers.empty();
	}

	void ThreadControl::PrintStillPassiveBuffers() const {
		for (const PassiveBufferEntry& entry : this->m_passiveBuffers) {
			const BufferInterface* const buf = entry.buffer;
			std::cout << "\tBuffer Id: " << buf->GetBufferId()
			          << " [" << static_cast<size_t>(entry.range.Start())
			          << "; " << static_cast<size_t>(entry.range.End()) << "]"
			          << (buf->IsInActiveList() ? " (ActiveAndPassive)" : " (Passive)")
			          << std::endl;
		}
	}
#endif