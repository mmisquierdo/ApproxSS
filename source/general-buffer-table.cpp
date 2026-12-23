#include "general-buffer-table.h"

#include <algorithm>


GeneralBufferTable::GeneralBufferTable(size_t initialCap) {
    Reserve(initialCap);
}

GeneralBufferTable::~GeneralBufferTable() = default;

void GeneralBufferTable::Reserve(size_t initialCap) {
    size_t cap = 16;
    while (cap < initialCap) {
        cap <<= 1;
    }
    if (cap > m_slots.size()) {
        Rehash(cap);
    }
}

void GeneralBufferTable::Insert(const GeneralBufferKey& key, std::unique_ptr<BufferInterface> buf) {
    if (__builtin_expect((m_size + 1) * 2 > m_slots.size(), 0)) {
        const size_t newCap = m_slots.empty() ? 8192 : (m_slots.size() * 2);
        Rehash(newCap);
    }

    BufferInterface* ptr = buf.get();
    size_t idx = HashKey(key) & m_mask;
    while (m_slots[idx].value != nullptr) {
        idx = (idx + 1) & m_mask;
    }

    m_slots[idx].key   = key;
    m_slots[idx].value = std::move(buf);
    ++m_size;
    UpdateMru(key, ptr);
}

std::vector<const GeneralBufferTable::Slot*> GeneralBufferTable::SortedEntries() const {
    std::vector<const Slot*> out;
    out.reserve(m_size);
    for (const Slot& s : m_slots) {
        if (s.value != nullptr) {
            out.push_back(&s);
        }
    }
    std::sort(out.begin(), out.end(), [](const Slot* a, const Slot* b) {
        return a->key < b->key;
    });
    return out;
}

void GeneralBufferTable::Rehash(size_t newCap) {
    std::vector<Slot> next(newCap);
    const size_t newMask = newCap - 1;

    for (Slot& s : m_slots) {
        if (s.value == nullptr) {
            continue;
        }
        size_t idx = HashKey(s.key) & newMask;
        while (next[idx].value != nullptr) {
            idx = (idx + 1) & newMask;
        }
        next[idx] = std::move(s);
    }

    m_slots.swap(next);
    m_mask = newMask;
}