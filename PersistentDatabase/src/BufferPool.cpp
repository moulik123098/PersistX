#include "BufferPool.h"

#include <iostream>

BufferPool::BufferPool(DiskManager& disk, size_t capacity)
    : capacity(capacity), disk(disk) {}

void BufferPool::touch(int pageId) {
    auto it = lruMap.find(pageId);
    if (it != lruMap.end()) {
        lruList.splice(lruList.begin(), lruList, it->second);
    } else {
        lruList.push_front(pageId);
        lruMap[pageId] = lruList.begin();
    }
}

bool BufferPool::evict() {
    for (auto rit = lruList.rbegin(); rit != lruList.rend(); ++rit) {
        int victimId = *rit;
        auto pinIt = pinCounts.find(victimId);
        if (pinIt != pinCounts.end() && pinIt->second > 0) {
            continue;
        }

        if (dirty.count(victimId) && dirty[victimId]) {
            std::cout << "[BUFFER] Evicting dirty page " << victimId
                      << " — flushing to disk first.\n";
            disk.writePage(cache.at(victimId));
        } else {
            std::cout << "[BUFFER] Evicting clean page " << victimId
                      << " — no flush needed.\n";
        }

        lruList.erase(lruMap.at(victimId));
        lruMap.erase(victimId);
        cache.erase(victimId);
        dirty.erase(victimId);
        pinCounts.erase(victimId);
        return true;
    }

    std::cerr << "[BUFFER WARNING] All cached pages are pinned; cannot evict.\n";
    return false;
}

Page& BufferPool::getPage(int pageId) {
    if (cache.count(pageId)) {
        std::cout << "[BUFFER] Cache hit  — Page " << pageId << "\n";
        touch(pageId);
        return cache.at(pageId);
    }

    std::cout << "[BUFFER] Cache miss — Page " << pageId << " loading from disk.\n";

    if (cache.size() >= capacity) {
        std::cout << "[BUFFER] Cache full (" << capacity << " pages). Evicting LRU page.\n";
        evict();
    }

    if (auto page = disk.readPage(pageId)) {
        cache.emplace(pageId, std::move(*page));
    } else {
        std::cerr << "[BUFFER ERROR] Page " << pageId << " not found on disk.\n";
        cache.emplace(pageId, Page(pageId));
    }

    dirty[pageId] = false;
    pinCounts[pageId] = 0;
    touch(pageId);
    return cache.at(pageId);
}

BufferPool::PageGuard BufferPool::fetchPinnedPage(int pageId) {
    Page& page = getPage(pageId);
    pinCounts[pageId]++;
    return PageGuard(this, &page, pageId);
}

void BufferPool::pinPage(int pageId) {
    if (cache.count(pageId)) {
        pinCounts[pageId]++;
    }
}

void BufferPool::unpinPage(int pageId, bool isDirty) {
    if (isDirty) {
        dirty[pageId] = true;
    }
    auto it = pinCounts.find(pageId);
    if (it != pinCounts.end() && it->second > 0) {
        it->second--;
    }
}

void BufferPool::markDirty(int pageId) {
    dirty[pageId] = true;
}

bool BufferPool::inCache(int pageId) {
    return cache.count(pageId) > 0;
}

int BufferPool::getPinCount(int pageId) const {
    auto it = pinCounts.find(pageId);
    return it != pinCounts.end() ? it->second : 0;
}

void BufferPool::flushAll() {
    std::cout << "[BUFFER] Flushing all dirty pages to disk.\n";
    int flushed = 0;
    for (auto& [pageId, page] : cache) {
        if (dirty.count(pageId) && dirty[pageId]) {
            disk.writePage(page);
            dirty[pageId] = false;
            flushed++;
        }
    }
    std::cout << "[BUFFER] Flushed " << flushed << " dirty page(s).\n";
}

void BufferPool::displayStats() {
    std::cout << "\n[BUFFER POOL STATS]\n";
    std::cout << "  Capacity : " << capacity << " pages\n";
    std::cout << "  Cached   : " << cache.size() << " pages\n";
    std::cout << "  Free     : " << (capacity > cache.size() ? capacity - cache.size() : 0) << " slots\n";
    std::cout << "  Pages in cache: ";
    for (const auto& [pageId, _] : cache) {
        std::cout << pageId
                  << (dirty.count(pageId) && dirty.at(pageId) ? "(dirty" : "(clean");
        int pins = getPinCount(pageId);
        if (pins > 0) {
            std::cout << ",pin=" << pins;
        }
        std::cout << ") ";
    }
    std::cout << "\n";
}
