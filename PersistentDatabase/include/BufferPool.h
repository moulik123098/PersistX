#ifndef BUFFERPOOL_H
#define BUFFERPOOL_H

#include <list>
#include <string>
#include <unordered_map>

#include "DiskManager.h"
#include "Page.h"

static constexpr size_t BUFFER_POOL_CAPACITY = 10;

class BufferPool {
private:
    std::unordered_map<int, Page> cache;
    std::unordered_map<int, bool> dirty;
    std::unordered_map<int, int> pinCounts;
    std::list<int> lruList;
    std::unordered_map<int, std::list<int>::iterator> lruMap;

    size_t capacity;
    DiskManager& disk;

    void touch(int pageId);
    bool evict();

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
    bool inCache(int pageId);
    void flushAll();

    size_t cacheSize() const { return cache.size(); }
    size_t cacheCapacity() const { return capacity; }
    int getPinCount(int pageId) const;
    void displayStats();
};

#endif
