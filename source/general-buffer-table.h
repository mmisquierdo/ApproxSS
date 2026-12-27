#ifndef GENERAL_BUFFER_TABLE_H
#define GENERAL_BUFFER_TABLE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "pin.H"
#include "buffer-interface.h"

struct GeneralBufferKey {
    ADDRINT startAddress    = 0;
    ADDRINT endAddress      = 0;
    int64_t bufferId        = 0;
    int64_t configurationId = 0;
    size_t  dataSizeInBytes = 0;
    bool    isPrecise       = false;

    inline bool operator==(const GeneralBufferKey& o) const {
        return startAddress    == o.startAddress
            && endAddress      == o.endAddress
            && bufferId        == o.bufferId
            && configurationId == o.configurationId
            && dataSizeInBytes == o.dataSizeInBytes
            && isPrecise       == o.isPrecise;
    }

    inline bool operator<(const GeneralBufferKey& o) const {
        if (startAddress    != o.startAddress)    return startAddress    < o.startAddress;
        if (endAddress      != o.endAddress)      return endAddress      < o.endAddress;
        if (bufferId        != o.bufferId)        return bufferId        < o.bufferId;
        if (configurationId != o.configurationId) return configurationId < o.configurationId;
        if (dataSizeInBytes != o.dataSizeInBytes) return dataSizeInBytes < o.dataSizeInBytes;
        return isPrecise < o.isPrecise;
    }
};

class GeneralBufferTable {
    public:
        struct Slot {
            GeneralBufferKey                 key;
            std::unique_ptr<BufferInterface> value; // nullptr == empty slot
        };

    private:
        std::vector<Slot> m_slots;
        size_t            m_mask      = 0;
        size_t            m_size      = 0;
        GeneralBufferKey  m_mruKey[2]{};
        BufferInterface*  m_mruVal[2]{nullptr, nullptr};
        uint8_t           m_mruRecent = 0;

        static inline uint64_t Mix64(uint64_t x) {
            x ^= x >> 30;
            x *= 0xbf58476d1ce4e5b9ULL;
            x ^= x >> 27;
            x *= 0x94d049bb133111ebULL;
            x ^= x >> 31;
            return x;
        }

        static inline uint64_t HashKey(const GeneralBufferKey& k) {
            uint64_t h = static_cast<uint64_t>(k.startAddress);
            h ^= static_cast<uint64_t>(k.endAddress) * 0x9e3779b97f4a7c15ULL;
            h ^= static_cast<uint64_t>(k.bufferId)   * 0x517cc1b727220a95ULL;
            h ^= (static_cast<uint64_t>(k.configurationId) << 17)
            ^ (static_cast<uint64_t>(k.dataSizeInBytes) << 1)
            ^ static_cast<uint64_t>(k.isPrecise);
            return Mix64(h);
        }

        inline void UpdateMru(const GeneralBufferKey& key, BufferInterface* ptr) {
            const uint8_t victim = m_mruRecent ^ 1;
            m_mruKey[victim] = key;
            m_mruVal[victim] = ptr;
            m_mruRecent      = victim;
        }

        __attribute__((noinline))
        void Rehash(size_t newCap);

    public:
        GeneralBufferTable() = default;
        explicit GeneralBufferTable(size_t initialCap);
        ~GeneralBufferTable();

        GeneralBufferTable(const GeneralBufferTable&)            = delete;
        GeneralBufferTable& operator=(const GeneralBufferTable&) = delete;

        void Reserve(size_t initialCap = 8192);

        inline BufferInterface* Find(const GeneralBufferKey& key) {
            if (m_mruVal[0] != nullptr && m_mruKey[0] == key) { //(__builtin_expect(m_mruVal[0] != nullptr && m_mruKey[0] == key, 1))
                m_mruRecent = 0;
                return m_mruVal[0];
            }
            if (m_mruVal[1] != nullptr && m_mruKey[1] == key) {
                m_mruRecent = 1;
                return m_mruVal[1];
            }
            if (__builtin_expect(m_slots.empty(), 0)) {
                return nullptr;
            }

            size_t idx = HashKey(key) & m_mask;
            while (true) {
                Slot& s = m_slots[idx];
                if (s.value == nullptr) {
                    return nullptr;
                }
                if (s.key == key) {
                    BufferInterface* ptr = s.value.get();
                    UpdateMru(key, ptr);
                    return ptr;
                }
                idx = (idx + 1) & m_mask;
            }
        }

        void Insert(const GeneralBufferKey& key, std::unique_ptr<BufferInterface> buf);

        std::vector<const Slot*> SortedEntries() const;

        // Fast unordered iteration (e.g., next_period() or cleanup)
        template <typename Fn>
        void ForEach(Fn&& fn) const {
            for (const Slot& s : m_slots) {
                if (s.value != nullptr) {
                    fn(s.key, *s.value);
                }
            }
        }

        inline size_t Size() const { return m_size; }

};

#endif /*GENERAL_BUFFER_TABLE*/