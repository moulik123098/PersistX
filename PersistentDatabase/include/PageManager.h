#ifndef PAGEMANAGER_H
#define PAGEMANAGER_H

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "BufferPool.h"
#include "DiskManager.h"
#include "Page.h"
#include "WALManager.h"

class QueryEngine;

class PageManager {
private:
    std::vector<int> pageIds;
    int nextPageId;
    uint64_t totalRecords;
    DiskManager disk;
    BufferPool buffer;
    WALManager wal;
    QueryEngine* qe;

    Page& allocatePage();
    int findWritablePage(const std::string& key, const std::string& value);
    std::optional<int> findPageWithKey(const std::string& key);
    void syncMetadataPage();
    void recoverFromWAL(std::vector<Page>& pages);

public:
    PageManager(const std::string& dir = "data");

    void insert(const std::string& key, const std::string& value);
    std::optional<std::string> search(const std::string& key);
    bool remove(const std::string& key);

    void display();
    Page* getPage(int pageId);

    size_t pageCount() const { return pageIds.size(); }
    size_t recordCount() const { return static_cast<size_t>(totalRecords); }
    DatabaseMetadata getMetadata();

    void flushAll();
    void displayBufferStats() { buffer.displayStats(); }

    BufferPool& getBuffer()        { return buffer; }
    std::vector<int>& getPageIds() { return pageIds; }

    void setQueryEngine(QueryEngine* engine) { qe = engine; }
};

#endif
