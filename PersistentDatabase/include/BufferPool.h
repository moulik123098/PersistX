#ifndef BUFFERPOOL_H
#define BUFFERPOOL_H

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

#include "DiskManager.h"
#include "Page.h"

static constexpr size_t BUFFER_POOL_CAPACITY = 10;

class BufferPool {
private:
    struct Frame {
        Page page;
        int pageId = -1;
        bool occupied = false;
        bool dirty = false;
        int pinCount = 0;
        uint64_t accessCount = 0;
        uint64_t lastAccess = 0;
        uint64_t prevAccess = 0;
    };

    std::deque<Frame> frames;
    std::vector<size_t> freeFrames;
    std::unordered_map<int, size_t> pageTable;

    uint64_t accessTick;
    size_t capacity;
    DiskManager& disk;

    void touch(size_t frameIdx);
    bool isBetterVictim(const Frame& cand, const Frame& best) const;
    bool evict(size_t& freedFrameIdx);
    size_t acquireFrame();

public:
    class PageGuard {
    private:
        BufferPool* pool;
        Page* page;
        int pageId;
        bool dirtyFlag;

    public:
        PageGuard() : pool(nullptr), page(nullptr), pageId(-1), dirtyFlag(false) {}
        PageGuard(BufferPool* pool, Page* page, int pageId)
            : pool(pool), page(page), pageId(pageId), dirtyFlag(false) {}

        PageGuard(const PageGuard&) = delete;
        PageGuard& operator=(const PageGuard&) = delete;

        PageGuard(PageGuard&& other) noexcept
            : pool(other.pool), page(other.page), pageId(other.pageId), dirtyFlag(other.dirtyFlag) {
            other.pool = nullptr;
            other.page = nullptr;
            other.pageId = -1;
            other.dirtyFlag = false;
        }

        PageGuard& operator=(PageGuard&& other) noexcept {
            if (this != &other) {
                release();
                pool = other.pool;
                page = other.page;
                pageId = other.pageId;
                dirtyFlag = other.dirtyFlag;
                other.pool = nullptr;
                other.page = nullptr;
                other.pageId = -1;
                other.dirtyFlag = false;
            }
            return *this;
        }

        ~PageGuard() { release(); }

        void markDirty() { dirtyFlag = true; }
        Page& get() { return *page; }
        const Page& get() const { return *page; }
        Page* operator->() { return page; }
        const Page* operator->() const { return page; }

        void release() {
            if (pool && pageId >= 0) {
                pool->unpinPage(pageId, dirtyFlag);
                pool = nullptr;
                page = nullptr;
                pageId = -1;
                dirtyFlag = false;
            }
        }
    };

    BufferPool(DiskManager& disk, size_t capacity = BUFFER_POOL_CAPACITY);

    Page& getPage(int pageId);
    PageGuard fetchPinnedPage(int pageId);
    void pinPage(int pageId);
    void unpinPage(int pageId, bool isDirty = false);
    void markDirty(int pageId);
    bool inCache(int pageId) const;
    void flushAll();

    size_t cacheSize() const { return pageTable.size(); }
    size_t cacheCapacity() const { return capacity; }
    int getPinCount(int pageId) const;
    uint64_t getAccessCount(int pageId) const;
    void displayStats() const;
};

#endif
