#ifndef QUERYENGINE_H
#define QUERYENGINE_H

#include <optional>
#include <string>
#include <vector>

#include "BPlusTree.h"
#include "Record.h"

class QueryEngine {
private:
    BPlusTree& tree;

public:
    explicit QueryEngine(BPlusTree& tree);

    void rebuild();

    std::optional<std::string> get(const std::string& key);
    std::vector<Record> listAll();
    std::vector<Record> filterByPrefix(const std::string& prefix);
    std::vector<Record> rangeQuery(const std::string& startKey, const std::string& endKey);

    void displayAll();
    void displayPrefix(const std::string& prefix);
    void displayRange(const std::string& startKey, const std::string& endKey);
    void displayIndex();
};

#endif
