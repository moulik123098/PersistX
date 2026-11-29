#include "BufferPool.h"

#include <iostream>

BufferPool::BufferPool(DiskManager& disk, size_t capacity)
    : frames(capacity), accessTick(0), capacity(capacity), disk(disk) {
    freeFrames.reserve(capacity);
    for (size_t i = capacity; i > 0; --i) {
        freeFrames.push_back(i - 1);
    }
    pageTable.reserve(capacity * 2);
}

void BufferPool::touch(size_t frameIdx) {
    Frame& f = frames[frameIdx];
    f.prevAccess = f.lastAccess;
    f.lastAccess = ++accessTick;
    f.accessCount++;
}

bool BufferPool::isBetterVictim(const Frame& cand, const Frame& best) const {
    const bool candOneHit = (cand.accessCount < 2);
    const bool bestOneHit = (best.accessCount < 2);

    // Scan resistance: evict single-access pages before pages accessed >= 2 times.
    if (candOneHit != bestOneHit) {
        return candOneHit;
    }

    if (candOneHit) {
        // Among one-hit pages, prefer evicting leaf/data pages over internal/metadata nodes.
        const bool candIsMetaOrInternal =
            (cand.page.getPageType() == PageType::BTREE_INTERNAL ||
             cand.page.getPageType() == PageType::METADATA);
        const bool bestIsMetaOrInternal =
            (best.page.getPageType() == PageType::BTREE_INTERNAL ||
             best.page.getPageType() == PageType::METADATA);
        if (candIsMetaOrInternal != bestIsMetaOrInternal) {
            return !candIsMetaOrInternal;
        }
        return cand.lastAccess < best.lastAccess;
    }

    // LRU-2 among hot pages: evict the one with the oldest 2nd-most-recent access.
    if (cand.prevAccess != best.prevAccess) {
        return cand.prevAccess < best.prevAccess;
    }
    return cand.lastAccess < best.lastAccess;
}

bool BufferPool::evict(size_t& freedFrameIdx) {
    bool found = false;
    size_t victimIdx = 0;

    for (size_t i = 0; i < frames.size(); ++i) {
        const Frame& f = frames[i];
        if (!f.occupied || f.pinCount > 0) {
            continue;
        }
        if (!found || isBetterVictim(f, frames[victimIdx])) {
            victimIdx = i;
            found = true;
        }
    }

    if (!found) {
        std::cerr << "[BUFFER WARNING] All cached pages are pinned; cannot evict.\n";
        return false;
    }

    Frame& victim = frames[victimIdx];
    if (victim.dirty) {
        std::cout << "[BUFFER] Evicting dirty page " << victim.pageId
                  << " — flushing to disk first.\n";
        disk.writePage(victim.page);
    } else {
        std::cout << "[BUFFER] Evicting clean page " << victim.pageId
                  << " — no flush needed.\n";
    }

    pageTable.erase(victim.pageId);
    victim.pageId = -1;
    victim.occupied = false;
    victim.dirty = false;
    victim.pinCount = 0;
    victim.accessCount = 0;
    victim.lastAccess = 0;
    victim.prevAccess = 0;

    freedFrameIdx = victimIdx;
    return true;
}

size_t BufferPool::acquireFrame() {
    if (!freeFrames.empty()) {
        size_t idx = freeFrames.back();
        freeFrames.pop_back();
        return idx;
    }

    std::cout << "[BUFFER] Cache full (" << capacity << " pages). Evicting LRU-2 page.\n";
    size_t freedIdx = 0;
    if (evict(freedIdx)) {
        return freedIdx;
    }

    // Emergency overflow frame when all frames are pinned (deque keeps existing pointers valid).
    frames.emplace_back();
    return frames.size() - 1;
}

Page& BufferPool::getPage(int pageId) {
    auto it = pageTable.find(pageId);
    if (it != pageTable.end()) {
        std::cout << "[BUFFER] Cache hit  — Page " << pageId << "\n";
        touch(it->second);
        return frames[it->second].page;
    }

    std::cout << "[BUFFER] Cache miss — Page " << pageId << " loading from disk.\n";

    size_t frameIdx = acquireFrame();
    Frame& f = frames[frameIdx];

    if (!disk.readPageInto(pageId, f.page)) {
        std::cerr << "[BUFFER ERROR] Page " << pageId << " not found on disk.\n";
        f.page.init(pageId, PageType::DATA);
    }

    f.pageId = pageId;
    f.occupied = true;
    f.dirty = false;
    f.pinCount = 0;
    f.accessCount = 0;
    f.lastAccess = 0;
    f.prevAccess = 0;

    pageTable[pageId] = frameIdx;
    touch(frameIdx);
    return f.page;
}

BufferPool::PageGuard BufferPool::fetchPinnedPage(int pageId) {
    Page& page = getPage(pageId);
    size_t frameIdx = pageTable.at(pageId);
    frames[frameIdx].pinCount++;
    return PageGuard(this, &page, pageId);
}

void BufferPool::pinPage(int pageId) {
    auto it = pageTable.find(pageId);
    if (it != pageTable.end()) {
        frames[it->second].pinCount++;
    }
}

void BufferPool::unpinPage(int pageId, bool isDirty) {
    auto it = pageTable.find(pageId);
    if (it == pageTable.end()) return;
    Frame& f = frames[it->second];
    if (isDirty) {
        f.dirty = true;
    }
    if (f.pinCount > 0) {
        f.pinCount--;
    }
}

void BufferPool::markDirty(int pageId) {
    auto it = pageTable.find(pageId);
    if (it != pageTable.end()) {
        frames[it->second].dirty = true;
    }
}

bool BufferPool::inCache(int pageId) const {
    return pageTable.count(pageId) > 0;
}

int BufferPool::getPinCount(int pageId) const {
    auto it = pageTable.find(pageId);
    return it != pageTable.end() ? frames[it->second].pinCount : 0;
}

uint64_t BufferPool::getAccessCount(int pageId) const {
    auto it = pageTable.find(pageId);
    return it != pageTable.end() ? frames[it->second].accessCount : 0;
}

void BufferPool::flushAll() {
    std::cout << "[BUFFER] Flushing all dirty pages to disk.\n";
    int flushed = 0;
    for (Frame& f : frames) {
        if (f.occupied && f.dirty) {
            disk.writePage(f.page);
            f.dirty = false;
            flushed++;
        }
    }
    std::cout << "[BUFFER] Flushed " << flushed << " dirty page(s).\n";
}

void BufferPool::displayStats() const {
    std::cout << "\n[BUFFER POOL STATS]\n";
    std::cout << "  Capacity : " << capacity << " pages\n";
    std::cout << "  Cached   : " << pageTable.size() << " pages\n";
    std::cout << "  Free     : " << (capacity > pageTable.size() ? capacity - pageTable.size() : 0) << " slots\n";
    std::cout << "  Pages in cache: ";
    for (const Frame& f : frames) {
        if (!f.occupied) continue;
        std::cout << f.pageId
                  << (f.dirty ? "(dirty" : "(clean")
                  << ",k=" << f.accessCount;
        if (f.pinCount > 0) {
            std::cout << ",pin=" << f.pinCount;
        }
        std::cout << ") ";
    }
    std::cout << "\n";
}
