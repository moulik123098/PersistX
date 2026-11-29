#include "PageManager.h"

#include <iostream>

PageManager::PageManager(const std::string& dir)
    : disk(dir), buffer(disk), wal(dir), tree(buffer, disk) {
    tree.initOrLoad();

    if (wal.hasPendingEntries()) {
        recoverFromWAL();
    }

    std::cout << "[PAGE MANAGER] B+ Tree ready (root=" << tree.getRootPageId()
              << ", height=" << tree.getTreeHeight()
              << ", records=" << tree.getRecordCount() << ").\n";
}

void PageManager::recoverFromWAL() {
    auto entries = wal.readPending();
    std::cout << "[WAL] Found " << entries.size()
              << " unfinished operation(s) since last checkpoint. Redoing...\n";

    for (const auto& entry : entries) {
        if (entry.op == WALOp::INSERT) {
            tree.insert(entry.key, entry.value);
            std::cout << "[WAL REDO] INSERT key=\"" << entry.key << "\"\n";
        } else if (entry.op == WALOp::REMOVE) {
            tree.remove(entry.key);
            std::cout << "[WAL REDO] REMOVE key=\"" << entry.key << "\"\n";
        }
    }

    tree.flush();
    wal.writeCheckpoint();
    std::cout << "[WAL] Redo complete. State restored from crash.\n";
}

void PageManager::insert(const std::string& key, const std::string& value) {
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

    wal.append(WALOp::INSERT, key, value);
    tree.insert(key, value);
}

std::optional<std::string> PageManager::search(const std::string& key) {
    return tree.get(key);
}

bool PageManager::remove(const std::string& key) {
    wal.append(WALOp::REMOVE, key);
    if (tree.remove(key)) {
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
    wal.writeCheckpoint();
}
