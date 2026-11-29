#ifndef PAGEMANAGER_H
#define PAGEMANAGER_H

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "BPlusTree.h"
#include "BufferPool.h"
#include "DiskManager.h"
#include "Page.h"
#include "WALManager.h"

class QueryEngine;

class PageManager {
private:
    DiskManager disk;
    BufferPool buffer;
    WALManager wal;
    BPlusTree tree;

    void recoverFromWAL(const std::vector<WALEntry>& pending);

public:
    PageManager(const std::string& dir = "data");

    void insert(const std::string& key, const std::string& value);
    std::optional<std::string> search(const std::string& key);
    bool remove(const std::string& key);

    void display();
    Page* getPage(int pageId);

    size_t pageCount() { return tree.getNodeCount(); }
    size_t recordCount() const { return tree.getRecordCount(); }
    DatabaseMetadata getMetadata() { return tree.getMetadata(); }

    void flushAll();
    void displayBufferStats() { buffer.displayStats(); }

    BufferPool& getBuffer() { return buffer; }
    BPlusTree& getTree()    { return tree; }
    WALManager& getWAL()    { return wal; }

    void setQueryEngine(QueryEngine*) {}
};

#endif
