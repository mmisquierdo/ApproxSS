#include "layered-access.h"

std::string StringifyLevels(const std::vector<int64_t>& layers) {
    std::string str;
    if (layers.empty()) return str;

    str += std::to_string(layers[0]);
    for (size_t i = 1; i < layers.size(); ++i) {
        str += '.' + std::to_string(layers[i]);
    }
    return str;
}

AccessLayerTrie::AccessLayerTrie() {
    m_nodes.emplace_back(); // index 0 = synthetic empty root (sequenceHash = 0, path = {})
    m_current = &m_nodes[0];
}

void AccessLayerTrie::ExportOverallToMap(LayeredAccess& overallOut) const {
    for (size_t idx = 1; idx < m_nodes.size(); ++idx) {
        const LayerNode& n = m_nodes[idx];
        AccumulateIntoMap(overallOut, n.sequenceHash, n.overall, n.path);
    }
}

#if BUFFERS_LAYERED_COUNTER
void AccessLayerTrie::ExportBuffersToMap(LayeredAccess& buffersOut) const {
    for (size_t idx = 1; idx < m_nodes.size(); ++idx) {
        const LayerNode& n = m_nodes[idx];
        AccumulateIntoMap(buffersOut, n.sequenceHash, n.buffers, n.path);
    }
}
#endif

void AccessLayerTrie::AccumulateIntoMap(LayeredAccess& out, const int64_t hash, const AccessCounter& counter, const std::vector<int64_t>& path) {
    uint64_t any = 0;
    for (size_t i = 0; i < counter.size(); ++i) {
        any |= counter[i];
    }
    if (any == 0) {
        return;
    }

    const auto lb = out.lower_bound(hash);
    if (lb == out.end() || out.key_comp()(hash, lb->first)) {
        out.emplace_hint(lb, hash, std::make_pair(counter, path));
    } else {
        for (size_t i = 0; i < counter.size(); ++i) {
            lb->second.first[i] += counter[i];
        }
    }
}

LayerNode* AccessLayerTrie::FindOrCreateChild(LayerNode* cur, const int64_t levelId) {
    for (const auto& kv : cur->children) {
        if (kv.first == levelId) {
            cur->lastChildId = levelId;
            cur->lastChild   = kv.second;
            return kv.second;
        }
    }

    m_nodes.emplace_back();
    LayerNode* child    = &m_nodes.back();
    child->parent       = cur;
    child->path         = cur->path;
    child->path.push_back(levelId);
    child->sequenceHash = HashValue(levelId, cur->sequenceHash);

    cur->children.emplace_back(levelId, child);
    cur->lastChildId = levelId;
    cur->lastChild   = child;
    return child;
}