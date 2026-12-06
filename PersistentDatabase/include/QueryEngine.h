#ifndef QUERYENGINE_H
#define QUERYENGINE_H

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "BPlusTree.h"
#include "Record.h"

class QueryEngine {
private:
    BPlusTree& tree;

public:
    explicit QueryEngine(BPlusTree& tree);

    void rebuild();

    std::optional<std::string> get(std::string_view key);
    std::vector<Record> listAll();
    std::vector<Record> filterByPrefix(std::string_view prefix);
    std::vector<Record> rangeQuery(std::string_view startKey, std::string_view endKey);

    void displayAll();
    void displayPrefix(std::string_view prefix);
    void displayRange(std::string_view startKey, std::string_view endKey);
    void displayIndex();
};

#endif
