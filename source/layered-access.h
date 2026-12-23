#ifndef LAYERED_ACCESS_H
#define LAYERED_ACCESS_H

#include <climits>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>
#include <map>
#include "compiling-options.h"

inline int64_t HashValue(const int64_t value, const int64_t previous = 0) {
    return previous ^ (value + 0x9E3779B97F4A7C15LL + (previous << 6) + (previous >> 2));
}

std::string StringifyLevels(const std::vector<int64_t>& layers);

// --- Types ---
typedef std::array<uint64_t, AccessTypes::Size> AccessCounter;
typedef std::map<int64_t, std::pair<AccessCounter, std::vector<int64_t>>> LayeredAccess; //<hash, <counter, layer list>>

struct LayerNode {
    // --- Hot cache line (64 bytes for 2-element AccessCounter) ---
    LayerNode*    parent       = nullptr;
    int64_t       lastChildId  = INT64_MIN;
    LayerNode*    lastChild    = nullptr;
    int64_t       sequenceHash = 0;
    AccessCounter overall{};
    #if BUFFERS_LAYERED_COUNTER
        AccessCounter buffers{};
    #endif

    // --- Cold metadata (touched only on MRU miss or Fini) ---
    std::vector<std::pair<int64_t, LayerNode*>> children;
    std::vector<int64_t> path;
};

class AccessLayerTrie {
    public:
        AccessLayerTrie();

        inline void FlushOverall(AccessCounter& overallCounter) {
            for (size_t i = 0; i < overallCounter.size(); ++i) {
                m_current->overall[i] += overallCounter[i];
                overallCounter[i] = 0;
            }
        }

        #if BUFFERS_LAYERED_COUNTER
            inline void FlushBuffers(AccessCounter& buffersCounter) {
                for (size_t i = 0; i < buffersCounter.size(); ++i) {
                    m_current->buffers[i] += buffersCounter[i];
                    buffersCounter[i] = 0;
                }
            }
        #endif

        inline void StartLevel(const int64_t levelId) {
            if (__builtin_expect(m_current->lastChildId == levelId, 1)) {
                m_current = m_current->lastChild;
                return;
            }
            m_current = FindOrCreateChild(m_current, levelId);
        }

        inline void EndLevel() {
            if (__builtin_expect(m_current->parent != nullptr, 1)) {
                m_current = m_current->parent;
            }
        }

        inline int64_t CurrentSequenceHash() const { return m_current->sequenceHash; }
        inline const std::vector<int64_t>& CurrentLevels() const { return m_current->path; }

        void ExportOverallToMap(LayeredAccess& overallOut) const;

        #if BUFFERS_LAYERED_COUNTER
            void ExportBuffersToMap(LayeredAccess& buffersOut) const;
        #endif

    private:
        static void AccumulateIntoMap(LayeredAccess& out, int64_t hash, const AccessCounter& counter, const std::vector<int64_t>& path);

        __attribute__((noinline)) LayerNode* FindOrCreateChild(LayerNode* cur, int64_t levelId);

        std::deque<LayerNode> m_nodes;
        LayerNode*            m_current = nullptr;
};

#endif /*LAYERED_ACCESS_H*/