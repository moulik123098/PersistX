#include "PageManager.h"

#include <iostream>

PageManager::PageManager(const std::string& dir, WALSyncMode walMode)
    : disk(dir), buffer(disk), wal(dir, 1, walMode), tree(buffer, disk) {
    tree.initOrLoad();
    wal.ensureMinLSN(tree.getCheckpointLSN() + 1);

    auto pending = wal.readPending();
    if (!pending.empty()) {
        recoverFromWAL(pending);
    }

    std::cout << "[PAGE MANAGER] B+ Tree ready (root=" << tree.getRootPageId()
              << ", height=" << tree.getTreeHeight()
              << ", records=" << tree.getRecordCount()
              << ", checkpointLSN=" << tree.getCheckpointLSN() << ").\n";
}

void PageManager::recoverFromWAL(const std::vector<WALEntry>& pending) {
    std::cout << "[WAL] Found " << pending.size()
              << " unfinished operation(s) since last checkpoint. Redoing...\n";

    const uint64_t ckptLSN = tree.getCheckpointLSN();
    for (const auto& entry : pending) {
        if (entry.lsn > 0 && entry.lsn <= ckptLSN) {
            continue;
        }
        if (entry.op == WALOp::INSERT) {
            tree.insert(entry.key, entry.value, entry.lsn);
            std::cout << "[WAL REDO] INSERT LSN=" << entry.lsn
                      << " key=\"" << entry.key << "\"\n";
        } else if (entry.op == WALOp::REMOVE) {
            tree.remove(entry.key, entry.lsn);
            std::cout << "[WAL REDO] REMOVE LSN=" << entry.lsn
                      << " key=\"" << entry.key << "\"\n";
        }
    }

    tree.flush();
    wal.clear();
    std::cout << "[WAL] Redo complete. State restored from crash.\n";
}

void PageManager::insert(std::string_view key, std::string_view value) {
    if (key.size() > BPlusTree::MAX_KEY_SIZE) {
        std::cerr << "[PAGE MANAGER ERROR] Key \"" << key
                  << "\" exceeds max key size (" << BPlusTree::MAX_KEY_SIZE << " bytes).\n";
        return;
    }
    if (key.size() + value.size() > BPlusTree::MAX_RECORD_BYTES) {
        std::cerr << "[PAGE MANAGER ERROR] Record \"" << key
                  << "\" exceeds max single-page payload (" << BPlusTree::MAX_RECORD_BYTES << " bytes).\n";
        return;
    }

    uint64_t lsn = wal.append(WALOp::INSERT, key, value);
    tree.insert(key, value, lsn);
}

std::optional<std::string> PageManager::search(std::string_view key) {
    return tree.get(key);
}

bool PageManager::remove(std::string_view key) {
    uint64_t lsn = wal.append(WALOp::REMOVE, key);
    if (tree.remove(key, lsn)) {
        return true;
    }
    std::cout << "[PAGE MANAGER] Key \"" << key << "\" not found.\n";
    return false;
}

void PageManager::display() {
    tree.displayTree();
}

Page* PageManager::getPage(int pageId) {
    if (pageId < 0) return nullptr;
    return &buffer.getPage(pageId);
}

void PageManager::flushAll() {
    tree.flush();
    wal.clear();
}
