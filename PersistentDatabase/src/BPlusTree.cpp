#include "BPlusTree.h"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <iostream>

BPlusTree::BPlusTree(BufferPool& buffer, DiskManager& disk)
    : buffer(buffer),
      disk(disk),
      rootPageId(-1),
      nextPageId(1),
      freeListHeadPageId(-1),
      bloomPageId(-1),
      recordCount(0),
      checkpointLSN(0),
      lastAppliedLSN(0),
      activeOpLSN(0) {}

void BPlusTree::stampLSN(Page& page) const {
    if (activeOpLSN > page.getLSN()) {
        page.setLSN(activeOpLSN);
    }
}

void BPlusTree::syncMetadata() {
    auto guard = buffer.fetchPinnedPage(0);
    if (guard->getPageType() != PageType::METADATA) {
        guard->initMetadata(nextPageId, rootPageId, freeListHeadPageId, recordCount, bloomPageId);
    }
    DatabaseMetadata meta = guard->getMetadata();
    meta.formatVersion = Page::CURRENT_FORMAT_VERSION;
    meta.rootPageId = rootPageId;
    meta.nextPageId = nextPageId;
    meta.freeListHeadPageId = freeListHeadPageId;
    meta.bloomPageId = bloomPageId;
    meta.recordCount = recordCount;
    meta.checkpointLSN = checkpointLSN;
    guard->setMetadata(meta);
    stampLSN(guard.get());
    guard.markDirty();
}

void BPlusTree::updateBloom(std::string_view key, bool isAdd, uint64_t lsn) {
    if (bloomPageId < 0) return;
    auto bloomGuard = buffer.fetchPinnedPage(bloomPageId);
    if (lsn > 0 && lsn <= bloomGuard->getLSN()) {
        return;
    }
    if (isAdd) {
        CountingBloomFilter::add(key, bloomGuard->mutableRawData());
    } else {
        CountingBloomFilter::remove(key, bloomGuard->mutableRawData());
    }
    if (lsn > bloomGuard->getLSN()) {
        bloomGuard->setLSN(lsn);
    }
    bloomGuard.markDirty();
}

bool BPlusTree::bloomMayContain(std::string_view key) {
    if (bloomPageId < 0) return true;
    auto bloomGuard = buffer.fetchPinnedPage(bloomPageId);
    return CountingBloomFilter::mayContain(key, bloomGuard->rawData());
}

bool BPlusTree::mayContainKey(std::string_view key) {
    return bloomMayContain(key);
}

void BPlusTree::rebuildBloomFilter() {
    if (bloomPageId < 0) {
        bloomPageId = allocateNodePage(PageType::BLOOM);
    } else {
        auto bloomGuard = buffer.fetchPinnedPage(bloomPageId);
        bloomGuard->init(bloomPageId, PageType::BLOOM);
        bloomGuard.markDirty();
    }
    int leafId = findLeftmostLeaf();
    while (leafId != -1) {
        int nextId = -1;
        {
            auto guard = buffer.fetchPinnedPage(leafId);
            auto bloomGuard = buffer.fetchPinnedPage(bloomPageId);
            const int cnt = static_cast<int>(guard->getSlotCount());
            for (int i = 0; i < cnt; ++i) {
                CountingBloomFilter::add(guard->getKeyViewAt(i), bloomGuard->mutableRawData());
            }
            bloomGuard.markDirty();
            nextId = guard->getNextPageId();
        }
        leafId = nextId;
    }
    syncMetadata();
}

DatabaseMetadata BPlusTree::getMetadata() {
    auto guard = buffer.fetchPinnedPage(0);
    return guard->getMetadata();
}

int BPlusTree::allocateNodePage(PageType type) {
    if (freeListHeadPageId != -1) {
        int reusedId = freeListHeadPageId;
        auto guard = buffer.fetchPinnedPage(reusedId);
        freeListHeadPageId = guard->getNextPageId();
        guard->init(reusedId, type);
        guard.markDirty();
        syncMetadata();
        return reusedId;
    }

    int newId = nextPageId++;
    Page newPage(newId, type);
    disk.writePage(newPage);
    syncMetadata();
    return newId;
}

void BPlusTree::freeNodePage(int pageId) {
    if (pageId <= 0) return;
    {
        auto guard = buffer.fetchPinnedPage(pageId);
        guard->init(pageId, PageType::FREE);
        guard->setNextPageId(freeListHeadPageId);
        guard.markDirty();
    }
    freeListHeadPageId = pageId;
    syncMetadata();
}

void BPlusTree::initEmptyTree() {
    Page freshMeta;
    freshMeta.initMetadata(1, -1, -1, 0);
    disk.writePage(freshMeta);

    rootPageId = -1;
    nextPageId = 1;
    freeListHeadPageId = -1;
    bloomPageId = -1;
    recordCount = 0;
    checkpointLSN = 0;
    lastAppliedLSN = 0;

    int rootId = allocateNodePage(PageType::BTREE_LEAF);
    rootPageId = rootId;
    bloomPageId = allocateNodePage(PageType::BLOOM);
    syncMetadata();
    buffer.flushAll();
    disk.sync();
}

void BPlusTree::initOrLoad(bool skipLegacyImport) {
    auto metaOpt = disk.readPage(0);
    if (metaOpt && metaOpt->getPageType() == PageType::METADATA) {
        DatabaseMetadata meta = metaOpt->getMetadata();
        rootPageId = meta.rootPageId;
        nextPageId = meta.nextPageId >= 1 ? meta.nextPageId : 1;
        freeListHeadPageId = meta.freeListHeadPageId;
        bloomPageId = meta.bloomPageId;
        recordCount = meta.recordCount;
        checkpointLSN = meta.checkpointLSN;
        lastAppliedLSN = meta.checkpointLSN;
    } else {
        Page freshMeta;
        freshMeta.initMetadata(1, -1, -1, 0, -1);
        disk.writePage(freshMeta);
        rootPageId = -1;
        nextPageId = 1;
        freeListHeadPageId = -1;
        bloomPageId = -1;
        recordCount = 0;
        checkpointLSN = 0;
        lastAppliedLSN = 0;
    }

    if (rootPageId != -1) {
        return;
    }

    auto legacyDataPages = skipLegacyImport ? std::vector<Page>{} : disk.readAllPages();
    for (const auto& p : legacyDataPages) {
        if (p.getPageId() >= nextPageId) {
            nextPageId = p.getPageId() + 1;
        }
    }

    int newRootId = allocateNodePage(PageType::BTREE_LEAF);
    rootPageId = newRootId;
    bloomPageId = allocateNodePage(PageType::BLOOM);
    recordCount = 0;
    syncMetadata();

    if (!legacyDataPages.empty()) {
        size_t imported = 0;
        for (const auto& legacyPage : legacyDataPages) {
            for (const auto& rec : legacyPage.getSlots()) {
                insert(rec.key, rec.value);
                imported++;
            }
            freeNodePage(legacyPage.getPageId());
        }
        std::cout << "[B+ TREE] Imported " << imported
                  << " record(s) from " << legacyDataPages.size()
                  << " legacy DATA page(s) into B+ Tree.\n";
    }
    buffer.flushAll();
}

std::vector<BPlusTree::PathStep> BPlusTree::findLeafPath(std::string_view key) {
    std::vector<PathStep> path;
    int cur = rootPageId;
    while (cur >= 0) {
        auto guard = buffer.fetchPinnedPage(cur);
        if (guard->getPageType() == PageType::BTREE_LEAF) {
            path.push_back({cur, -1});
            break;
        }

        int idx = guard->btreeUpperBound(key);
        int childSlot = idx - 1;
        int nextChild = (childSlot < 0)
                            ? guard->getLeftmostChildPageId()
                            : guard->getChildAt(childSlot);
        path.push_back({cur, childSlot});
        cur = nextChild;
    }
    return path;
}

int BPlusTree::findLeftmostLeaf() {
    int cur = rootPageId;
    while (cur >= 0) {
        auto guard = buffer.fetchPinnedPage(cur);
        if (guard->getPageType() == PageType::BTREE_LEAF) {
            return cur;
        }
        cur = guard->getLeftmostChildPageId();
    }
    return -1;
}

std::optional<std::string> BPlusTree::get(std::string_view key) {
    if (rootPageId < 0) return std::nullopt;
    if (!bloomMayContain(key)) return std::nullopt;
    auto path = findLeafPath(key);
    if (path.empty()) return std::nullopt;

    int leafId = path.back().pageId;
    auto guard = buffer.fetchPinnedPage(leafId);
    int pos = guard->btreeLowerBound(key);
    if (pos < static_cast<int>(guard->getSlotCount()) && guard->getKeyViewAt(pos) == key) {
        return std::string(guard->getValueViewAt(pos));
    }
    return std::nullopt;
}

bool BPlusTree::canFitRecords(const std::vector<Record>& existing,
                              const std::vector<Record>& extra) const {
    size_t total = sizeof(SlottedPageHeader);
    for (const auto& r : existing) {
        total += sizeof(SlotEntry) + r.key.size() + r.value.size();
    }
    for (const auto& r : extra) {
        total += sizeof(SlotEntry) + r.key.size() + r.value.size();
    }
    return total <= PAGE_SIZE;
}

bool BPlusTree::canFitInternal(const std::vector<InternalItem>& items) const {
    size_t total = sizeof(SlottedPageHeader);
    for (const auto& it : items) {
        total += sizeof(SlotEntry) + it.key.size() + sizeof(int32_t);
    }
    return total <= PAGE_SIZE;
}

void BPlusTree::rewriteLeaf(Page& page, const std::vector<Record>& records) {
    page.btreeClearEntries();
    for (const auto& rec : records) {
        page.btreeInsertSorted(rec.key, rec.value);
    }
    stampLSN(page);
}

void BPlusTree::rewriteInternal(Page& page,
                                int32_t leftmostChild,
                                const std::vector<InternalItem>& items) {
    page.btreeClearEntries();
    page.setLeftmostChildPageId(leftmostChild);
    for (const auto& item : items) {
        page.btreeInsertChild(item.key, item.childPageId);
    }
    stampLSN(page);
}

bool BPlusTree::insert(std::string_view key, std::string_view value, uint64_t lsn) {
    if (key.size() > MAX_KEY_SIZE) {
        std::cerr << "[B+ TREE ERROR] Key \"" << key
                  << "\" exceeds max key size (" << MAX_KEY_SIZE << " bytes).\n";
        return false;
    }
    if (key.size() + value.size() > MAX_RECORD_BYTES) {
        std::cerr << "[B+ TREE ERROR] Record \"" << key
                  << "\" exceeds max single-page payload (" << MAX_RECORD_BYTES << " bytes).\n";
        return false;
    }
    if (rootPageId < 0) {
        initEmptyTree();
    }

    activeOpLSN = lsn;
    if (lsn > lastAppliedLSN) {
        lastAppliedLSN = lsn;
    }

    auto path = findLeafPath(key);
    int leafId = path.back().pageId;
    path.pop_back(); // path now contains ancestors only

    {
        auto guard = buffer.fetchPinnedPage(leafId);
        if (guard->btreeCanInsert(key, value)) {
            bool wasUpdate = false;
            guard->btreeInsertSorted(key, value, &wasUpdate);
            stampLSN(guard.get());
            guard.markDirty();
            if (!wasUpdate) {
                recordCount++;
                updateBloom(key, true, lsn);
                syncMetadata();
                activeOpLSN = 0;
                std::cout << "[B+ TREE INSERT] Key \"" << key << "\" -> leaf page " << leafId << "\n";
                return true;
            }
            activeOpLSN = 0;
            std::cout << "[B+ TREE UPDATE] Key \"" << key << "\" -> leaf page " << leafId << "\n";
            return false;
        }
    }

    bool wasUpdate = false;
    splitAndInsertLeaf(path, leafId, key, value, wasUpdate);
    if (!wasUpdate) {
        recordCount++;
        updateBloom(key, true, lsn);
        syncMetadata();
        activeOpLSN = 0;
        std::cout << "[B+ TREE INSERT] Key \"" << key << "\" (after leaf split)\n";
        return true;
    }
    syncMetadata();
    activeOpLSN = 0;
    std::cout << "[B+ TREE UPDATE] Key \"" << key << "\" (after leaf split)\n";
    return false;
}

void BPlusTree::splitAndInsertLeaf(std::vector<PathStep>& path,
                                   int leafId,
                                   std::string_view key,
                                   std::string_view value,
                                   bool& wasUpdate) {
    std::vector<Record> entries;
    int32_t oldNext = -1;
    int32_t oldPrev = -1;

    {
        auto guard = buffer.fetchPinnedPage(leafId);
        oldNext = guard->getNextPageId();
        oldPrev = guard->getPrevPageId();
        entries = guard->getSlots();
    }

    auto it = std::lower_bound(entries.begin(), entries.end(), key,
                               [](const Record& r, std::string_view k) { return r.key < k; });
    if (it != entries.end() && it->key == key) {
        it->value.assign(value.data(), value.size());
        wasUpdate = true;
    } else {
        entries.insert(it, Record{std::string(key), std::string(value)});
        wasUpdate = false;
    }

    // Choose a split point so both left [0..splitIdx-1] and right [splitIdx..n-1] fit in PAGE_SIZE.
    const size_t n = entries.size();
    std::vector<size_t> prefixBytes(n + 1, sizeof(SlottedPageHeader));
    for (size_t i = 0; i < n; ++i) {
        prefixBytes[i + 1] = prefixBytes[i] + sizeof(SlotEntry) + entries[i].key.size() + entries[i].value.size();
    }
    const size_t totalPayloadAndSlots = prefixBytes[n] - sizeof(SlottedPageHeader);

    size_t splitIdx = 1;
    size_t bestDiff = SIZE_MAX;
    for (size_t idx = 1; idx < n; ++idx) {
        size_t leftBytes = prefixBytes[idx];
        size_t rightBytes = sizeof(SlottedPageHeader) + (prefixBytes[n] - prefixBytes[idx]);
        if (leftBytes <= PAGE_SIZE && rightBytes <= PAGE_SIZE) {
            size_t leftContent = leftBytes - sizeof(SlottedPageHeader);
            size_t target = totalPayloadAndSlots / 2;
            size_t diff = leftContent > target ? (leftContent - target) : (target - leftContent);
            if (diff < bestDiff) {
                bestDiff = diff;
                splitIdx = idx;
            }
        }
    }

    int rightLeafId = allocateNodePage(PageType::BTREE_LEAF);
    std::vector<Record> leftRecords(entries.begin(), entries.begin() + static_cast<std::ptrdiff_t>(splitIdx));
    std::vector<Record> rightRecords(entries.begin() + static_cast<std::ptrdiff_t>(splitIdx), entries.end());
    std::string sepKey = rightRecords.front().key;

    {
        auto leftGuard = buffer.fetchPinnedPage(leafId);
        rewriteLeaf(leftGuard.get(), leftRecords);
        leftGuard->setPrevPageId(oldPrev);
        leftGuard->setNextPageId(rightLeafId);
        leftGuard.markDirty();
    }
    {
        auto rightGuard = buffer.fetchPinnedPage(rightLeafId);
        rewriteLeaf(rightGuard.get(), rightRecords);
        rightGuard->setPrevPageId(leafId);
        rightGuard->setNextPageId(oldNext);
        rightGuard.markDirty();
    }
    if (oldNext != -1) {
        auto nextGuard = buffer.fetchPinnedPage(oldNext);
        nextGuard->setPrevPageId(rightLeafId);
        stampLSN(nextGuard.get());
        nextGuard.markDirty();
    }

    std::cout << "[B+ TREE SPLIT] Leaf " << leafId << " -> (" << leafId << ", " << rightLeafId
              << ") sep=\"" << sepKey << "\"\n";
    insertIntoParent(path, leafId, sepKey, rightLeafId);
}

void BPlusTree::insertIntoParent(std::vector<PathStep>& path,
                                 int leftChildId,
                                 const std::string& sepKey,
                                 int rightChildId) {
    int curLeft = leftChildId;
    std::string curKey = sepKey;
    int curRight = rightChildId;

    while (!path.empty()) {
        int parentId = path.back().pageId;
        path.pop_back();

        char childBuf[sizeof(int32_t)];
        std::memcpy(childBuf, &curRight, sizeof(int32_t));

        {
            auto parentGuard = buffer.fetchPinnedPage(parentId);
            if (parentGuard->btreeCanInsert(curKey, std::string_view(childBuf, sizeof(int32_t)))) {
                parentGuard->btreeInsertChild(curKey, curRight);
                stampLSN(parentGuard.get());
                parentGuard.markDirty();
                return;
            }
        }

        // Split internal node
        int32_t leftmost = -1;
        std::vector<InternalItem> items;
        {
            auto parentGuard = buffer.fetchPinnedPage(parentId);
            leftmost = parentGuard->getLeftmostChildPageId();
            const int cnt = static_cast<int>(parentGuard->getSlotCount());
            items.reserve(static_cast<size_t>(cnt + 1));
            for (int i = 0; i < cnt; ++i) {
                items.push_back({std::string(parentGuard->getKeyViewAt(i)), parentGuard->getChildAt(i)});
            }
        }

        auto pos = std::lower_bound(items.begin(), items.end(), curKey,
                                    [](const InternalItem& item, const std::string& k) {
                                        return item.key < k;
                                    });
        items.insert(pos, InternalItem{curKey, curRight});

        const size_t mid = items.size() / 2;
        std::string pushUpKey = items[mid].key;
        int32_t rightLeftmost = items[mid].childPageId;

        std::vector<InternalItem> leftItems(items.begin(), items.begin() + static_cast<std::ptrdiff_t>(mid));
        std::vector<InternalItem> rightItems(items.begin() + static_cast<std::ptrdiff_t>(mid + 1), items.end());

        int rightInternalId = allocateNodePage(PageType::BTREE_INTERNAL);

        {
            auto leftGuard = buffer.fetchPinnedPage(parentId);
            rewriteInternal(leftGuard.get(), leftmost, leftItems);
            leftGuard.markDirty();
        }
        {
            auto rightGuard = buffer.fetchPinnedPage(rightInternalId);
            rewriteInternal(rightGuard.get(), rightLeftmost, rightItems);
            rightGuard.markDirty();
        }

        std::cout << "[B+ TREE SPLIT] Internal " << parentId << " -> (" << parentId << ", "
                  << rightInternalId << ") pushUp=\"" << pushUpKey << "\"\n";

        curLeft = parentId;
        curKey = std::move(pushUpKey);
        curRight = rightInternalId;
    }

    // Reached above root: create a new root internal node
    int newRootId = allocateNodePage(PageType::BTREE_INTERNAL);
    {
        auto rootGuard = buffer.fetchPinnedPage(newRootId);
        rootGuard->setLeftmostChildPageId(curLeft);
        rootGuard->btreeInsertChild(curKey, curRight);
        stampLSN(rootGuard.get());
        rootGuard.markDirty();
    }
    rootPageId = newRootId;
    syncMetadata();
    std::cout << "[B+ TREE ROOT] New root page " << newRootId
              << " (sep=\"" << curKey << "\")\n";
}

bool BPlusTree::remove(std::string_view key, uint64_t lsn) {
    if (rootPageId < 0) return false;
    if (!bloomMayContain(key)) {
        std::cout << "[B+ TREE REMOVE] Key \"" << key << "\" not found.\n";
        return false;
    }

    activeOpLSN = lsn;
    if (lsn > lastAppliedLSN) {
        lastAppliedLSN = lsn;
    }

    auto path = findLeafPath(key);
    int leafId = path.back().pageId;
    path.pop_back();

    {
        auto guard = buffer.fetchPinnedPage(leafId);
        int pos = guard->btreeLowerBound(key);
        if (pos >= static_cast<int>(guard->getSlotCount()) || guard->getKeyViewAt(pos) != key) {
            activeOpLSN = 0;
            std::cout << "[B+ TREE REMOVE] Key \"" << key << "\" not found.\n";
            return false;
        }
        guard->btreeRemoveAt(pos);
        stampLSN(guard.get());
        guard.markDirty();
    }

    if (recordCount > 0) recordCount--;
    updateBloom(key, false, lsn);
    syncMetadata();
    std::cout << "[B+ TREE REMOVE] Key \"" << key << "\" removed from leaf " << leafId << "\n";

    if (leafId != rootPageId) {
        bool needRebalance = false;
        {
            auto guard = buffer.fetchPinnedPage(leafId);
            needRebalance = (guard->getRecordCount() == 0 || guard->getUsedSpace() < PAGE_SIZE / 4);
        }
        if (needRebalance) {
            rebalanceLeaf(path, leafId);
        }
    }
    activeOpLSN = 0;
    return true;
}

void BPlusTree::updateInternalSeparatorKey(Page& parent, int keySlot, const std::string& newKey) {
    int32_t childId = parent.getChildAt(keySlot);
    parent.btreeRemoveAt(keySlot);
    parent.btreeInsertChild(newKey, childId);
}

void BPlusTree::rebalanceLeaf(std::vector<PathStep>& path, int leafId) {
    if (path.empty() || leafId == rootPageId) return;

    PathStep parentStep = path.back();
    int parentId = parentStep.pageId;
    int childSlot = parentStep.childSlot;

    int leftSibId = -1;
    int rightSibId = -1;
    int parentKeyCount = 0;

    {
        auto parentGuard = buffer.fetchPinnedPage(parentId);
        parentKeyCount = static_cast<int>(parentGuard->getSlotCount());
        if (childSlot >= 0) {
            leftSibId = (childSlot == 0)
                            ? parentGuard->getLeftmostChildPageId()
                            : parentGuard->getChildAt(childSlot - 1);
        }
        if (childSlot + 1 < parentKeyCount) {
            rightSibId = parentGuard->getChildAt(childSlot + 1);
        }
    }

    std::vector<Record> leafRecs;
    int32_t leafNext = -1;
    {
        auto leafGuard = buffer.fetchPinnedPage(leafId);
        leafRecs = leafGuard->getSlots();
        leafNext = leafGuard->getNextPageId();
    }

    // 1. Try merging leaf into left sibling
    if (leftSibId != -1) {
        auto leftGuard = buffer.fetchPinnedPage(leftSibId);
        std::vector<Record> leftRecs = leftGuard->getSlots();
        if (canFitRecords(leftRecs, leafRecs)) {
            for (const auto& r : leafRecs) {
                leftGuard->btreeInsertSorted(r.key, r.value);
            }
            leftGuard->setNextPageId(leafNext);
            leftGuard.markDirty();
            leftGuard.release();

            if (leafNext != -1) {
                auto nextGuard = buffer.fetchPinnedPage(leafNext);
                nextGuard->setPrevPageId(leftSibId);
                nextGuard.markDirty();
            }

            freeNodePage(leafId);
            {
                auto parentGuard = buffer.fetchPinnedPage(parentId);
                parentGuard->btreeRemoveAt(childSlot);
                parentGuard.markDirty();
            }
            path.pop_back();
            rebalanceInternal(path, parentId);
            return;
        }
    }

    // 2. Try merging right sibling into leaf
    if (rightSibId != -1) {
        std::vector<Record> rightRecs;
        int32_t rightNext = -1;
        {
            auto rightGuard = buffer.fetchPinnedPage(rightSibId);
            rightRecs = rightGuard->getSlots();
            rightNext = rightGuard->getNextPageId();
        }
        if (canFitRecords(leafRecs, rightRecs)) {
            {
                auto leafGuard = buffer.fetchPinnedPage(leafId);
                for (const auto& r : rightRecs) {
                    leafGuard->btreeInsertSorted(r.key, r.value);
                }
                leafGuard->setNextPageId(rightNext);
                leafGuard.markDirty();
            }
            if (rightNext != -1) {
                auto nextGuard = buffer.fetchPinnedPage(rightNext);
                nextGuard->setPrevPageId(leafId);
                nextGuard.markDirty();
            }

            freeNodePage(rightSibId);
            {
                auto parentGuard = buffer.fetchPinnedPage(parentId);
                parentGuard->btreeRemoveAt(childSlot + 1);
                parentGuard.markDirty();
            }
            path.pop_back();
            rebalanceInternal(path, parentId);
            return;
        }
    }

    // 3. Try borrowing 1 record from left sibling
    if (leftSibId != -1) {
        auto leftGuard = buffer.fetchPinnedPage(leftSibId);
        int leftCount = static_cast<int>(leftGuard->getSlotCount());
        if (leftCount > 1) {
            auto borrowed = leftGuard->getRecordAt(leftCount - 1);
            auto leafGuard = buffer.fetchPinnedPage(leafId);
            auto parentGuard = buffer.fetchPinnedPage(parentId);
            char childBuf[sizeof(int32_t)];
            std::memcpy(childBuf, &leafId, sizeof(int32_t));
            if (borrowed &&
                leafGuard->btreeCanInsert(borrowed->key, borrowed->value) &&
                parentGuard->btreeCanInsert(borrowed->key, std::string_view(childBuf, sizeof(int32_t)))) {
                leftGuard->btreeRemoveAt(leftCount - 1);
                leftGuard.markDirty();

                leafGuard->btreeInsertSorted(borrowed->key, borrowed->value);
                leafGuard.markDirty();

                updateInternalSeparatorKey(parentGuard.get(), childSlot, borrowed->key);
                parentGuard.markDirty();
                return;
            }
        }
    }

    // 4. Try borrowing 1 record from right sibling
    if (rightSibId != -1) {
        auto rightGuard = buffer.fetchPinnedPage(rightSibId);
        int rightCount = static_cast<int>(rightGuard->getSlotCount());
        if (rightCount > 1) {
            auto borrowed = rightGuard->getRecordAt(0);
            auto nextFirst = rightGuard->getRecordAt(1);
            auto leafGuard = buffer.fetchPinnedPage(leafId);
            auto parentGuard = buffer.fetchPinnedPage(parentId);
            char childBuf[sizeof(int32_t)];
            std::memcpy(childBuf, &rightSibId, sizeof(int32_t));
            if (borrowed && nextFirst &&
                leafGuard->btreeCanInsert(borrowed->key, borrowed->value) &&
                parentGuard->btreeCanInsert(nextFirst->key, std::string_view(childBuf, sizeof(int32_t)))) {
                rightGuard->btreeRemoveAt(0);
                rightGuard.markDirty();

                leafGuard->btreeInsertSorted(borrowed->key, borrowed->value);
                leafGuard.markDirty();

                updateInternalSeparatorKey(parentGuard.get(), childSlot + 1, nextFirst->key);
                parentGuard.markDirty();
                return;
            }
        }
    }
}

void BPlusTree::rebalanceInternal(std::vector<PathStep>& path, int nodeId) {
    if (nodeId == rootPageId) {
        auto rootGuard = buffer.fetchPinnedPage(rootPageId);
        if (rootGuard->getSlotCount() == 0) {
            int32_t newRoot = rootGuard->getLeftmostChildPageId();
            rootGuard.release();
            freeNodePage(rootPageId);
            rootPageId = newRoot;
            syncMetadata();
            std::cout << "[B+ TREE ROOT] Collapsed root to page " << rootPageId << "\n";
        }
        return;
    }

    bool underfull = false;
    {
        auto guard = buffer.fetchPinnedPage(nodeId);
        underfull = (guard->getSlotCount() == 0 || guard->getUsedSpace() < PAGE_SIZE / 4);
    }
    if (!underfull || path.empty()) return;

    PathStep parentStep = path.back();
    int parentId = parentStep.pageId;
    int childSlot = parentStep.childSlot;

    int leftSibId = -1;
    int rightSibId = -1;
    int parentKeyCount = 0;

    {
        auto parentGuard = buffer.fetchPinnedPage(parentId);
        parentKeyCount = static_cast<int>(parentGuard->getSlotCount());
        if (childSlot >= 0) {
            leftSibId = (childSlot == 0)
                            ? parentGuard->getLeftmostChildPageId()
                            : parentGuard->getChildAt(childSlot - 1);
        }
        if (childSlot + 1 < parentKeyCount) {
            rightSibId = parentGuard->getChildAt(childSlot + 1);
        }
    }

    auto readInternal = [&](int id, int32_t& leftmost, std::vector<InternalItem>& items) {
        auto g = buffer.fetchPinnedPage(id);
        leftmost = g->getLeftmostChildPageId();
        items.clear();
        int cnt = static_cast<int>(g->getSlotCount());
        items.reserve(static_cast<size_t>(cnt));
        for (int i = 0; i < cnt; ++i) {
            items.push_back({std::string(g->getKeyViewAt(i)), g->getChildAt(i)});
        }
    };

    int32_t nodeLeftmost = -1;
    std::vector<InternalItem> nodeItems;
    readInternal(nodeId, nodeLeftmost, nodeItems);

    // 1. Merge into left sibling
    if (leftSibId != -1) {
        int32_t leftLeftmost = -1;
        std::vector<InternalItem> combined;
        readInternal(leftSibId, leftLeftmost, combined);

        std::string pullKey;
        {
            auto parentGuard = buffer.fetchPinnedPage(parentId);
            pullKey = std::string(parentGuard->getKeyViewAt(childSlot));
        }

        combined.push_back({pullKey, nodeLeftmost});
        combined.insert(combined.end(), nodeItems.begin(), nodeItems.end());

        if (canFitInternal(combined)) {
            {
                auto leftGuard = buffer.fetchPinnedPage(leftSibId);
                rewriteInternal(leftGuard.get(), leftLeftmost, combined);
                leftGuard.markDirty();
            }
            freeNodePage(nodeId);
            {
                auto parentGuard = buffer.fetchPinnedPage(parentId);
                parentGuard->btreeRemoveAt(childSlot);
                parentGuard.markDirty();
            }
            path.pop_back();
            rebalanceInternal(path, parentId);
            return;
        }
    }

    // 2. Merge right sibling into node
    if (rightSibId != -1) {
        int32_t rightLeftmost = -1;
        std::vector<InternalItem> rightItems;
        readInternal(rightSibId, rightLeftmost, rightItems);

        std::string pullKey;
        {
            auto parentGuard = buffer.fetchPinnedPage(parentId);
            pullKey = std::string(parentGuard->getKeyViewAt(childSlot + 1));
        }

        std::vector<InternalItem> combined = nodeItems;
        combined.push_back({pullKey, rightLeftmost});
        combined.insert(combined.end(), rightItems.begin(), rightItems.end());

        if (canFitInternal(combined)) {
            {
                auto nodeGuard = buffer.fetchPinnedPage(nodeId);
                rewriteInternal(nodeGuard.get(), nodeLeftmost, combined);
                nodeGuard.markDirty();
            }
            freeNodePage(rightSibId);
            {
                auto parentGuard = buffer.fetchPinnedPage(parentId);
                parentGuard->btreeRemoveAt(childSlot + 1);
                parentGuard.markDirty();
            }
            path.pop_back();
            rebalanceInternal(path, parentId);
            return;
        }
    }

    // 3. Borrow from left sibling via parent rotation
    if (leftSibId != -1) {
        int32_t leftLeftmost = -1;
        std::vector<InternalItem> leftItems;
        readInternal(leftSibId, leftLeftmost, leftItems);
        if (leftItems.size() > 1) {
            std::string parentSep;
            {
                auto parentGuard = buffer.fetchPinnedPage(parentId);
                parentSep = std::string(parentGuard->getKeyViewAt(childSlot));
            }

            InternalItem moved = leftItems.back();
            leftItems.pop_back();

            std::vector<InternalItem> newNodeItems;
            newNodeItems.push_back({parentSep, nodeLeftmost});
            newNodeItems.insert(newNodeItems.end(), nodeItems.begin(), nodeItems.end());

            auto parentGuard = buffer.fetchPinnedPage(parentId);
            char childBuf[sizeof(int32_t)];
            std::memcpy(childBuf, &nodeId, sizeof(int32_t));
            if (canFitInternal(newNodeItems) &&
                parentGuard->btreeCanInsert(moved.key, std::string_view(childBuf, sizeof(int32_t)))) {
                {
                    auto leftGuard = buffer.fetchPinnedPage(leftSibId);
                    rewriteInternal(leftGuard.get(), leftLeftmost, leftItems);
                    leftGuard.markDirty();
                }
                {
                    auto nodeGuard = buffer.fetchPinnedPage(nodeId);
                    rewriteInternal(nodeGuard.get(), moved.childPageId, newNodeItems);
                    nodeGuard.markDirty();
                }
                updateInternalSeparatorKey(parentGuard.get(), childSlot, moved.key);
                parentGuard.markDirty();
                return;
            }
        }
    }

    // 4. Borrow from right sibling via parent rotation
    if (rightSibId != -1) {
        int32_t rightLeftmost = -1;
        std::vector<InternalItem> rightItems;
        readInternal(rightSibId, rightLeftmost, rightItems);
        if (rightItems.size() > 1) {
            std::string parentSep;
            {
                auto parentGuard = buffer.fetchPinnedPage(parentId);
                parentSep = std::string(parentGuard->getKeyViewAt(childSlot + 1));
            }

            InternalItem moved = rightItems.front();
            rightItems.erase(rightItems.begin());

            std::vector<InternalItem> newNodeItems = nodeItems;
            newNodeItems.push_back({parentSep, rightLeftmost});

            auto parentGuard = buffer.fetchPinnedPage(parentId);
            char childBuf[sizeof(int32_t)];
            std::memcpy(childBuf, &rightSibId, sizeof(int32_t));
            if (canFitInternal(newNodeItems) &&
                parentGuard->btreeCanInsert(moved.key, std::string_view(childBuf, sizeof(int32_t)))) {
                {
                    auto rightGuard = buffer.fetchPinnedPage(rightSibId);
                    rewriteInternal(rightGuard.get(), moved.childPageId, rightItems);
                    rightGuard.markDirty();
                }
                {
                    auto nodeGuard = buffer.fetchPinnedPage(nodeId);
                    rewriteInternal(nodeGuard.get(), nodeLeftmost, newNodeItems);
                    nodeGuard.markDirty();
                }
                updateInternalSeparatorKey(parentGuard.get(), childSlot + 1, moved.key);
                parentGuard.markDirty();
                return;
            }
        }
    }
}

std::vector<Record> BPlusTree::listAll() {
    std::vector<Record> results;
    results.reserve(static_cast<size_t>(recordCount));
    int leafId = findLeftmostLeaf();

    while (leafId != -1) {
        int nextId = -1;
        {
            auto guard = buffer.fetchPinnedPage(leafId);
            auto recs = guard->getSlots();
            results.insert(results.end(),
                           std::make_move_iterator(recs.begin()),
                           std::make_move_iterator(recs.end()));
            nextId = guard->getNextPageId();
        }
        leafId = nextId;
    }
    return results;
}

std::vector<Record> BPlusTree::filterByPrefix(std::string_view prefix) {
    std::vector<Record> results;
    if (rootPageId < 0) return results;

    auto path = findLeafPath(prefix);
    if (path.empty()) return results;
    int leafId = path.back().pageId;
    bool firstLeaf = true;

    while (leafId != -1) {
        int nextId = -1;
        bool done = false;
        {
            auto guard = buffer.fetchPinnedPage(leafId);
            const int count = static_cast<int>(guard->getSlotCount());
            int startIdx = firstLeaf ? guard->btreeLowerBound(prefix) : 0;
            firstLeaf = false;

            for (int i = startIdx; i < count; ++i) {
                std::string_view k = guard->getKeyViewAt(i);
                if (k.size() < prefix.size() || k.compare(0, prefix.size(), prefix) != 0) {
                    done = true;
                    break;
                }
                results.push_back(Record{std::string(k), std::string(guard->getValueViewAt(i))});
            }
            nextId = guard->getNextPageId();
        }
        if (done) break;
        leafId = nextId;
    }
    return results;
}

std::vector<Record> BPlusTree::rangeQuery(std::string_view startKey, std::string_view endKey) {
    std::vector<Record> results;
    if (rootPageId < 0 || startKey > endKey) return results;

    auto path = findLeafPath(startKey);
    if (path.empty()) return results;
    int leafId = path.back().pageId;
    bool firstLeaf = true;

    while (leafId != -1) {
        int nextId = -1;
        bool done = false;
        {
            auto guard = buffer.fetchPinnedPage(leafId);
            const int count = static_cast<int>(guard->getSlotCount());
            int startIdx = firstLeaf ? guard->btreeLowerBound(startKey) : 0;
            firstLeaf = false;

            for (int i = startIdx; i < count; ++i) {
                std::string_view k = guard->getKeyViewAt(i);
                if (k > endKey) {
                    done = true;
                    break;
                }
                results.push_back(Record{std::string(k), std::string(guard->getValueViewAt(i))});
            }
            nextId = guard->getNextPageId();
        }
        if (done) break;
        leafId = nextId;
    }
    return results;
}

int BPlusTree::getTreeHeight() {
    if (rootPageId < 0) return 0;
    int height = 0;
    int cur = rootPageId;
    while (cur >= 0) {
        height++;
        auto guard = buffer.fetchPinnedPage(cur);
        if (guard->getPageType() == PageType::BTREE_LEAF) break;
        cur = guard->getLeftmostChildPageId();
    }
    return height;
}

size_t BPlusTree::getNodeCount() {
    if (rootPageId < 0) return 0;
    size_t count = 0;
    std::vector<int> stack{rootPageId};
    while (!stack.empty()) {
        int id = stack.back();
        stack.pop_back();
        count++;
        auto guard = buffer.fetchPinnedPage(id);
        if (guard->getPageType() == PageType::BTREE_INTERNAL) {
            stack.push_back(guard->getLeftmostChildPageId());
            const int cnt = static_cast<int>(guard->getSlotCount());
            for (int i = 0; i < cnt; ++i) {
                stack.push_back(guard->getChildAt(i));
            }
        }
    }
    return count;
}

void BPlusTree::displayNodeRecursive(int pageId, int depth) {
    if (pageId < 0) return;
    std::string indent(static_cast<size_t>(depth * 2), ' ');

    PageType type;
    int32_t leftmost = -1;
    int32_t nextLeaf = -1;
    std::vector<InternalItem> children;

    {
        auto guard = buffer.fetchPinnedPage(pageId);
        type = guard->getPageType();
        if (type == PageType::BTREE_LEAF) {
            nextLeaf = guard->getNextPageId();
            std::cout << indent << "[LEAF Page " << pageId << "] ("
                      << guard->getRecordCount() << " recs, "
                      << guard->getUsedSpace() << "/" << PAGE_SIZE << " B, next="
                      << nextLeaf << ")\n";
            const int cnt = static_cast<int>(guard->getSlotCount());
            for (int i = 0; i < cnt; ++i) {
                std::cout << indent << "  [" << std::setw(2) << i << "] "
                          << std::setw(16) << std::left << guard->getKeyViewAt(i)
                          << " => " << guard->getValueViewAt(i) << "\n";
            }
            return;
        }

        leftmost = guard->getLeftmostChildPageId();
        const int cnt = static_cast<int>(guard->getSlotCount());
        children.reserve(static_cast<size_t>(cnt));
        for (int i = 0; i < cnt; ++i) {
            children.push_back({std::string(guard->getKeyViewAt(i)), guard->getChildAt(i)});
        }

        std::cout << indent << "[INTERNAL Page " << pageId << "] ("
                  << cnt << " keys, leftmost=" << leftmost << ")\n";
        std::cout << indent << "  keys: ";
        for (size_t i = 0; i < children.size(); ++i) {
            if (i > 0) std::cout << ", ";
            std::cout << "\"" << children[i].key << "\"->p" << children[i].childPageId;
        }
        std::cout << "\n";
    }

    displayNodeRecursive(leftmost, depth + 1);
    for (const auto& c : children) {
        displayNodeRecursive(c.childPageId, depth + 1);
    }
}

void BPlusTree::displayTree() {
    std::cout << "\n[B+ TREE] root=" << rootPageId
              << " | height=" << getTreeHeight()
              << " | nodes=" << getNodeCount()
              << " | records=" << recordCount << "\n";
    std::cout << std::string(46, '=') << "\n";
    if (rootPageId >= 0) {
        displayNodeRecursive(rootPageId, 0);
    } else {
        std::cout << "  (empty tree)\n";
    }
}

void BPlusTree::displayLeaves() {
    std::cout << "\n[B+ TREE INDEX] root=" << rootPageId
              << " | height=" << getTreeHeight()
              << " | records=" << recordCount << "\n";
    std::cout << std::string(46, '-') << "\n";
    if (rootPageId < 0 || recordCount == 0) {
        std::cout << "  (empty)\n";
        return;
    }

    int leafId = findLeftmostLeaf();
    while (leafId != -1) {
        int nextId = -1;
        {
            auto guard = buffer.fetchPinnedPage(leafId);
            const int cnt = static_cast<int>(guard->getSlotCount());
            for (int i = 0; i < cnt; ++i) {
                std::cout << "  " << std::setw(16) << std::left << guard->getKeyViewAt(i)
                          << " → leaf page " << leafId << " slot " << i << "\n";
            }
            nextId = guard->getNextPageId();
        }
        leafId = nextId;
    }
}

void BPlusTree::flush() {
    if (lastAppliedLSN > checkpointLSN) {
        checkpointLSN = lastAppliedLSN;
    }
    syncMetadata();
    buffer.flushAll();
    disk.sync();
}
