#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "BufferPool.h"
#include "DiskManager.h"
#include "Page.h"

namespace fs = std::filesystem;

namespace {

struct TempDir {
    std::string path;
    explicit TempDir(const std::string& p) : path(p) {
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir() { fs::remove_all(path); }
};

} // namespace

int main() {
    TempDir tmp("/tmp/persistx_ctest_disk_buffer");

    // 1. Legacy text page migration into single binary persistx.db (Page 0 metadata + Page 1 data)
    {
        std::ofstream legacy(tmp.path + "/page_0.txt");
        legacy << "0\nalpha|val1\nbeta|val2\n";
    }

    {
        DiskManager disk(tmp.path);
        assert(fs::exists(tmp.path + "/persistx.db"));
        assert(disk.getPageCount() == 2); // Page 0 metadata + Page 1 data
        assert(fs::file_size(tmp.path + "/persistx.db") == 2 * PAGE_SIZE);

        auto meta = disk.readPage(0);
        assert(meta.has_value() && meta->getPageType() == PageType::METADATA);
        assert(meta->getMetadata().recordCount == 2);

        auto p1 = disk.readPage(1);
        assert(p1.has_value() && p1->getPageType() == PageType::DATA);
        assert(p1->search("alpha") == "val1");
        assert(p1->search("beta") == "val2");

        // 2. Positioned write beyond EOF zero-fills gaps + special characters preserved
        Page p4(4, PageType::DATA);
        assert(p4.insert("k|pipe", "v|pipe\nnewline"));
        assert(p4.insert("normal", "123"));
        disk.writePage(p4);
        disk.sync();

        assert(disk.getPageCount() == 5);
        assert(!disk.readPage(2).has_value());
        assert(!disk.readPage(3).has_value());
        assert(!disk.readPage(-1).has_value());

        auto readP4 = disk.readPage(4);
        assert(readP4.has_value());
        assert(readP4->search("k|pipe") == "v|pipe\nnewline");
        assert(readP4->search("normal") == "123");

        auto allData = disk.readAllPages();
        assert(allData.size() == 2); // Page 1 and Page 4

        // 3. BufferPool single-page reads, O(1) LRU eviction, and PageGuard pinning
        BufferPool pool(disk, 2);
        {
            auto guard1 = pool.fetchPinnedPage(1);
            assert(pool.getPinCount(1) == 1);
            assert(guard1->search("alpha") == "val1");

            Page& cached4 = pool.getPage(4);
            assert(cached4.search("normal") == "123");

            Page p3(3, PageType::DATA);
            assert(p3.insert("three", "val3"));
            disk.writePage(p3);

            // Loading page 3 must evict unpinned LRU page 4, keeping pinned page 1
            Page& cached3 = pool.getPage(3);
            assert(cached3.search("three") == "val3");
            assert(pool.inCache(1));
            assert(!pool.inCache(4));
            assert(pool.inCache(3));
        }
        assert(pool.getPinCount(1) == 0);

        // 4. Scan resistance (LRU-2): hot multi-hit pages survive sequential one-hit scan
        {
            BufferPool scanPool(disk, 3);
            for (int pid : {5, 6, 7, 8}) {
                Page p(pid, PageType::BTREE_LEAF);
                assert(p.insert("k", "v" + std::to_string(pid)));
                disk.writePage(p);
            }

            // Make pages 1 and 4 hot (>= 2 accesses, unpinned)
            scanPool.getPage(1);
            scanPool.getPage(1);
            scanPool.getPage(4);
            scanPool.getPage(4);
            assert(scanPool.getAccessCount(1) == 2);
            assert(scanPool.getAccessCount(4) == 2);

            // Sequential scan of one-hit pages 5, 6, 7, 8 must NOT evict hot pages 1 and 4
            for (int pid : {5, 6, 7, 8}) {
                scanPool.getPage(pid);
            }
            assert(scanPool.inCache(1));
            assert(scanPool.inCache(4));
            assert(scanPool.inCache(8));
            assert(!scanPool.inCache(5));
        }

        // 5. deletePage zeroes slot
        disk.deletePage(3);
        assert(!disk.readPage(3).has_value());
    }

    // 5. Reopen DiskManager and verify persistence + page-level checksum validation
    {
        DiskManager disk(tmp.path);
        auto p4 = disk.readPage(4);
        assert(p4.has_value());
        assert(p4->search("k|pipe") == "v|pipe\nnewline");
        assert(p4->verifyChecksum());
    }

    // 6. Flip a byte in Page 4 payload on disk -> readPage must reject corrupt checksum
    {
        std::fstream raw(tmp.path + "/persistx.db", std::ios::in | std::ios::out | std::ios::binary);
        std::streamoff payloadByte = static_cast<std::streamoff>(4 * PAGE_SIZE + PAGE_SIZE - 10);
        raw.seekg(payloadByte, std::ios::beg);
        char b = 0;
        raw.read(&b, 1);
        b ^= 0x55;
        raw.seekp(payloadByte, std::ios::beg);
        raw.write(&b, 1);
        raw.flush();
    }
    {
        DiskManager disk(tmp.path);
        assert(!disk.readPage(4).has_value());
    }

    std::cout << "[PASS] test_disk_and_buffer\n";
    return 0;
}
