#include "PageManager.h"
#include "QueryEngine.h"

#include <iostream>

PageManager::PageManager(const std::string& dir)
    : nextPageId(1), totalRecords(0), disk(dir), buffer(disk), wal(dir), qe(nullptr) {
    auto metaPage = disk.readPage(0);
    auto pages = disk.readAllPages();

    if (metaPage && metaPage->getPageType() == PageType::METADATA) {
        DatabaseMetadata meta = metaPage->getMetadata();
        nextPageId = meta.nextPageId >= 1 ? meta.nextPageId : 1;
        totalRecords = meta.recordCount;
    } else {
        Page freshMeta;
        freshMeta.initMetadata(1, -1, -1, 0);
        disk.writePage(freshMeta);
    }

    if (wal.hasPendingEntries()) {
        recoverFromWAL(pages);
    }

    if (pages.empty()) {
        std::cout << "[PAGE MANAGER] No existing data found. Starting fresh.\n";
        allocatePage();
    } else {
        totalRecords = 0;
        for (const auto& p : pages) {
            pageIds.push_back(p.getPageId());
            totalRecords += p.getRecordCount();
            if (p.getPageId() >= nextPageId) {
                nextPageId = p.getPageId() + 1;
            }
        }
        syncMetadataPage();
        std::cout << "[PAGE MANAGER] Restored " << pageIds.size() << " page(s) ("
                  << totalRecords << " records).\n";
    }
}

void PageManager::syncMetadataPage() {
    Page& metaPage = buffer.getPage(0);
    if (metaPage.getPageType() != PageType::METADATA) {
        metaPage.initMetadata(nextPageId, -1, -1, totalRecords);
    } else {
        DatabaseMetadata meta = metaPage.getMetadata();
        meta.nextPageId = nextPageId;
        meta.recordCount = totalRecords;
        metaPage.setMetadata(meta);
    }
    buffer.markDirty(0);
}

DatabaseMetadata PageManager::getMetadata() {
    return buffer.getPage(0).getMetadata();
}

void PageManager::recoverFromWAL(std::vector<Page>& pages) {
    auto entries = wal.readPending();
    std::cout << "[WAL] Found " << entries.size()
              << " unfinished operation(s) since last checkpoint. Redoing...\n";

    int maxPageId = nextPageId - 1;
    for (const auto& p : pages) {
        if (p.getPageId() > maxPageId) maxPageId = p.getPageId();
    }
    if (maxPageId < 0) maxPageId = 0;

    for (const auto& entry : entries) {
        if (entry.op == WALOp::INSERT) {
            bool done = false;
            for (auto& page : pages) {
                if (page.search(entry.key)) {
                    if (page.canInsert(entry.key, entry.value)) {
                        page.loadRecord(entry.key, entry.value);
                        done = true;
                    } else {
                        page.remove(entry.key);
                    }
                    break;
                }
            }
            if (!done) {
                for (auto& page : pages) {
                    if (page.canInsert(entry.key, entry.value)) {
                        page.loadRecord(entry.key, entry.value);
                        done = true;
                        break;
                    }
                }
            }
            if (!done) {
                int newId = ++maxPageId;
                Page newPage(newId, PageType::DATA);
                newPage.loadRecord(entry.key, entry.value);
                pages.push_back(std::move(newPage));
            }
            std::cout << "[WAL REDO] INSERT key=\"" << entry.key << "\"\n";
        } else if (entry.op == WALOp::REMOVE) {
            for (auto& page : pages) {
                if (page.search(entry.key)) {
                    page.remove(entry.key);
                    break;
                }
            }
            std::cout << "[WAL REDO] REMOVE key=\"" << entry.key << "\"\n";
        }
    }

    nextPageId = maxPageId + 1;
    totalRecords = 0;
    for (const auto& page : pages) {
        totalRecords += page.getRecordCount();
        disk.writePage(page);
    }
    syncMetadataPage();
    buffer.flushAll();
    wal.writeCheckpoint();
    std::cout << "[WAL] Redo complete. State restored from crash.\n";
}

Page& PageManager::allocatePage() {
    int id = nextPageId++;
    pageIds.push_back(id);
    Page newPage(id, PageType::DATA);
    disk.writePage(newPage);
    syncMetadataPage();
    return buffer.getPage(id);
}

std::optional<int> PageManager::findPageWithKey(const std::string& key) {
    if (qe) {
        if (auto loc = qe->getLocation(key)) {
            return loc->pageId;
        }
        return std::nullopt;
    }
    for (int id : pageIds) {
        if (buffer.getPage(id).search(key)) {
            return id;
        }
    }
    return std::nullopt;
}

int PageManager::findWritablePage(const std::string& key, const std::string& value) {
    if (!pageIds.empty()) {
        int lastId = pageIds.back();
        if (buffer.getPage(lastId).canInsert(key, value)) {
            return lastId;
        }
        for (int id : pageIds) {
            if (id != lastId && buffer.getPage(id).canInsert(key, value)) {
                return id;
            }
        }
    }
    std::cout << "[PAGE MANAGER] Existing pages full for \"" << key << "\". Allocating new page.\n";
    return allocatePage().getPageId();
}

void PageManager::insert(const std::string& key, const std::string& value) {
    constexpr size_t maxPayload = PAGE_SIZE - sizeof(SlottedPageHeader) - sizeof(SlotEntry);
    if (key.size() + value.size() > maxPayload) {
        std::cerr << "[PAGE MANAGER ERROR] Record \"" << key
                  << "\" exceeds maximum single-page payload (" << maxPayload << " bytes).\n";
        return;
    }

    wal.append(WALOp::INSERT, key, value);

    if (auto existingPageId = findPageWithKey(key)) {
        Page& existingPage = buffer.getPage(*existingPageId);
        if (existingPage.canInsert(key, value)) {
            if (auto slot = existingPage.insertAndGetSlot(key, value)) {
                buffer.markDirty(*existingPageId);
                if (qe) qe->IndexInsert(key, *existingPageId, *slot);
                return;
            }
        } else {
            // Updated record no longer fits on existing page; move it cleanly.
            if (existingPage.remove(key)) {
                buffer.markDirty(*existingPageId);
                int targetId = findWritablePage(key, value);
                Page& targetPage = buffer.getPage(targetId);
                if (auto slot = targetPage.insertAndGetSlot(key, value)) {
                    buffer.markDirty(targetId);
                    if (qe) qe->IndexInsert(key, targetId, *slot);
                }
                return;
            }
        }
    }

    int targetId = findWritablePage(key, value);
    Page& page = buffer.getPage(targetId);
    if (auto slot = page.insertAndGetSlot(key, value)) {
        buffer.markDirty(targetId);
        totalRecords++;
        syncMetadataPage();
        if (qe) qe->IndexInsert(key, targetId, *slot);
    }
}

std::optional<std::string> PageManager::search(const std::string& key) {
    if (qe) {
        return qe->get(key);
    }
    for (int id : pageIds) {
        if (auto result = buffer.getPage(id).search(key)) {
            return result;
        }
    }
    return std::nullopt;
}

bool PageManager::remove(const std::string& key) {
    wal.append(WALOp::REMOVE, key);

    if (qe) {
        if (auto loc = qe->getLocation(key)) {
            Page& page = buffer.getPage(loc->pageId);
            if (page.remove(key)) {
                buffer.markDirty(loc->pageId);
                if (totalRecords > 0) totalRecords--;
                syncMetadataPage();
                qe->IndexRemove(key);
                return true;
            }
        }
        std::cout << "[PAGE MANAGER] Key \"" << key << "\" not found.\n";
        return false;
    }

    for (int id : pageIds) {
        Page& page = buffer.getPage(id);
        if (page.remove(key)) {
            buffer.markDirty(id);
            if (totalRecords > 0) totalRecords--;
            syncMetadataPage();
            return true;
        }
    }
    std::cout << "[PAGE MANAGER] Key \"" << key << "\" not found.\n";
    return false;
}

void PageManager::display() {
    std::cout << "\n[PAGE MANAGER] " << pageIds.size() << " data page(s) | "
              << totalRecords << " total record(s)\n";
    std::cout << std::string(42, '=') << "\n";
    for (int id : pageIds) {
        buffer.getPage(id).display();
        std::cout << "\n";
    }
}

Page* PageManager::getPage(int pageId) {
    for (int id : pageIds)
        if (id == pageId) return &buffer.getPage(pageId);
    return nullptr;
}

void PageManager::flushAll() {
    syncMetadataPage();
    buffer.flushAll();
    wal.writeCheckpoint();
}
