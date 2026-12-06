#include "QueryEngine.h"

#include <iomanip>
#include <iostream>

QueryEngine::QueryEngine(BPlusTree& tree) : tree(tree) {
    std::cout << "[INDEX] Using on-disk B+ Tree (root=" << tree.getRootPageId()
              << ", height=" << tree.getTreeHeight()
              << ", entries=" << tree.getRecordCount() << ").\n";
}

void QueryEngine::rebuild() {
    tree.rebuildBloomFilter();
    std::cout << "[INDEX] B+ Tree persisted on disk; Bloom filter refreshed.\n";
    std::cout << "[INDEX] root=" << tree.getRootPageId()
              << " | height=" << tree.getTreeHeight()
              << " | nodes=" << tree.getNodeCount()
              << " | bloomPage=" << tree.getBloomPageId()
              << " | entries=" << tree.getRecordCount() << "\n";
}

std::optional<std::string> QueryEngine::get(std::string_view key) {
    return tree.get(key);
}

std::vector<Record> QueryEngine::listAll() {
    return tree.listAll();
}

std::vector<Record> QueryEngine::filterByPrefix(std::string_view prefix) {
    return tree.filterByPrefix(prefix);
}

std::vector<Record> QueryEngine::rangeQuery(std::string_view startKey,
                                            std::string_view endKey) {
    return tree.rangeQuery(startKey, endKey);
}

void QueryEngine::displayAll() {
    auto results = listAll();
    std::cout << "\n[QUERY] All records (" << results.size() << " total)\n";
    std::cout << std::string(40, '-') << "\n";
    if (results.empty()) { std::cout << "  (no records)\n"; return; }
    for (const auto& r : results)
        std::cout << "  " << std::setw(16) << std::left << r.key
                  << " => " << r.value << "\n";
}

void QueryEngine::displayPrefix(std::string_view prefix) {
    auto results = filterByPrefix(prefix);
    std::cout << "\n[QUERY] Prefix \"" << prefix
              << "\" (" << results.size() << " found)\n";
    std::cout << std::string(40, '-') << "\n";
    if (results.empty()) { std::cout << "  (no matches)\n"; return; }
    for (const auto& r : results)
        std::cout << "  " << std::setw(16) << std::left << r.key
                  << " => " << r.value << "\n";
}

void QueryEngine::displayRange(std::string_view startKey,
                               std::string_view endKey) {
    auto results = rangeQuery(startKey, endKey);
    std::cout << "\n[QUERY] Range [\"" << startKey << "\" → \"" << endKey
              << "\"] (" << results.size() << " found)\n";
    std::cout << std::string(40, '-') << "\n";
    if (results.empty()) { std::cout << "  (no matches)\n"; return; }
    for (const auto& r : results)
        std::cout << "  " << std::setw(16) << std::left << r.key
                  << " => " << r.value << "\n";
}

void QueryEngine::displayIndex() {
    tree.displayLeaves();
}
