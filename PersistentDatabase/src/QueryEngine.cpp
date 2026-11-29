#include "QueryEngine.h"

#include <iomanip>
#include <iostream>

QueryEngine::QueryEngine(BPlusTree& tree) : tree(tree) {
    std::cout << "[INDEX] Using on-disk B+ Tree (root=" << tree.getRootPageId()
              << ", height=" << tree.getTreeHeight()
              << ", entries=" << tree.getRecordCount() << ").\n";
}

void QueryEngine::rebuild() {
    std::cout << "[INDEX] B+ Tree is persisted on disk (no full-table rebuild needed).\n";
    std::cout << "[INDEX] root=" << tree.getRootPageId()
              << " | height=" << tree.getTreeHeight()
              << " | nodes=" << tree.getNodeCount()
              << " | entries=" << tree.getRecordCount() << "\n";
}

std::optional<std::string> QueryEngine::get(const std::string& key) {
    return tree.get(key);
}

std::vector<Record> QueryEngine::listAll() {
    return tree.listAll();
}

std::vector<Record> QueryEngine::filterByPrefix(const std::string& prefix) {
    return tree.filterByPrefix(prefix);
}

std::vector<Record> QueryEngine::rangeQuery(const std::string& startKey,
                                            const std::string& endKey) {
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

void QueryEngine::displayPrefix(const std::string& prefix) {
    auto results = filterByPrefix(prefix);
    std::cout << "\n[QUERY] Prefix \"" << prefix
              << "\" (" << results.size() << " found)\n";
    std::cout << std::string(40, '-') << "\n";
    if (results.empty()) { std::cout << "  (no matches)\n"; return; }
    for (const auto& r : results)
        std::cout << "  " << std::setw(16) << std::left << r.key
                  << " => " << r.value << "\n";
}

void QueryEngine::displayRange(const std::string& startKey,
                               const std::string& endKey) {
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
