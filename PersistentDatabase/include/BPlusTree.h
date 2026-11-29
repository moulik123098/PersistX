#ifndef BPLUSTREE_H
#define BPLUSTREE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "BufferPool.h"
#include "DiskManager.h"
#include "Page.h"
#include "Record.h"

class BPlusTree {
public:
    static constexpr size_t MAX_KEY_SIZE = 512;
    static constexpr size_t MAX_RECORD_BYTES =
        PAGE_SIZE - sizeof(SlottedPageHeader) - sizeof(SlotEntry);

private:
    struct PathStep {
        int pageId;
        int childSlot; // -1 for leftmostChild, >= 0 for slot child
    };

    struct InternalItem {
        std::string key;
        int32_t childPageId;
    };

    BufferPool& buffer;
    DiskManager& disk;

    int32_t rootPageId;
    int32_t nextPageId;
    int32_t freeListHeadPageId;
    uint64_t recordCount;
    uint64_t checkpointLSN;
    uint64_t lastAppliedLSN;
    uint64_t activeOpLSN;

    void syncMetadata();
    void stampLSN(Page& page) const;
    int allocateNodePage(PageType type);
    void freeNodePage(int pageId);

    std::vector<PathStep> findLeafPath(const std::string& key);
    int findLeftmostLeaf();

    void splitAndInsertLeaf(std::vector<PathStep>& path,
                            int leafId,
                            const std::string& key,
                            const std::string& value,
                            bool& wasUpdate);
    void insertIntoParent(std::vector<PathStep>& path,
                          int leftChildId,
                          const std::string& sepKey,
                          int rightChildId);

    void rebalanceLeaf(std::vector<PathStep>& path, int leafId);
    void rebalanceInternal(std::vector<PathStep>& path, int nodeId);
    bool canFitRecords(const std::vector<Record>& existing,
                       const std::vector<Record>& extra) const;
    bool canFitInternal(const std::vector<InternalItem>& items) const;
    void rewriteLeaf(Page& page, const std::vector<Record>& records);
    void rewriteInternal(Page& page, int32_t leftmostChild, const std::vector<InternalItem>& items);
    void updateInternalSeparatorKey(Page& parent, int keySlot, const std::string& newKey);

    void displayNodeRecursive(int pageId, int depth);

public:
    BPlusTree(BufferPool& buffer, DiskManager& disk);

    void initOrLoad(bool skipLegacyImport = false);
    void initEmptyTree();

    // Returns true if a new key was inserted, false if an existing key was updated.
    bool insert(const std::string& key, const std::string& value, uint64_t lsn = 0);
    std::optional<std::string> get(const std::string& key);
    bool remove(const std::string& key, uint64_t lsn = 0);

    std::vector<Record> listAll();
    std::vector<Record> filterByPrefix(const std::string& prefix);
    std::vector<Record> rangeQuery(const std::string& startKey, const std::string& endKey);

    int32_t getRootPageId() const { return rootPageId; }
    int32_t getNextPageId() const { return nextPageId; }
    int32_t getFreeListHeadPageId() const { return freeListHeadPageId; }
    size_t getRecordCount() const { return static_cast<size_t>(recordCount); }
    uint64_t getCheckpointLSN() const { return checkpointLSN; }
    uint64_t getLastAppliedLSN() const { return lastAppliedLSN; }
    int getTreeHeight();
    size_t getNodeCount();

    DatabaseMetadata getMetadata();
    void displayTree();
    void displayLeaves();
    void flush();
};

#endif
