#ifndef BPLUSTREE_H
#define BPLUSTREE_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "BloomFilter.h"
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
    int32_t bloomPageId;
    uint64_t recordCount;
    uint64_t checkpointLSN;
    uint64_t lastAppliedLSN;
    uint64_t activeOpLSN;

    void syncMetadata();
    void stampLSN(Page& page) const;
    int allocateNodePage(PageType type);
    void freeNodePage(int pageId);

    void updateBloom(std::string_view key, bool isAdd, uint64_t lsn);
    bool bloomMayContain(std::string_view key);

    std::vector<PathStep> findLeafPath(std::string_view key);
    int findLeftmostLeaf();

    void splitAndInsertLeaf(std::vector<PathStep>& path,
                            int leafId,
                            std::string_view key,
                            std::string_view value,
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
    bool insert(std::string_view key, std::string_view value, uint64_t lsn = 0);
    std::optional<std::string> get(std::string_view key);
    bool remove(std::string_view key, uint64_t lsn = 0);

    bool mayContainKey(std::string_view key);
    void rebuildBloomFilter();

    std::vector<Record> listAll();
    std::vector<Record> filterByPrefix(std::string_view prefix);
    std::vector<Record> rangeQuery(std::string_view startKey, std::string_view endKey);

    int32_t getRootPageId() const { return rootPageId; }
    int32_t getNextPageId() const { return nextPageId; }
    int32_t getFreeListHeadPageId() const { return freeListHeadPageId; }
    int32_t getBloomPageId() const { return bloomPageId; }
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
