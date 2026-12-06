#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

#include "PageManager.h"
#include "QueryEngine.h"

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
    TempDir tmp("/tmp/persistx_ctest_wal_recovery");
    uint64_t lsnAfterFirstCheckpoint = 0;

    // 1. Binary WAL1 logging, pageLSN stamping, and truncation on flushAll()
    {
        PageManager pm(tmp.path);
        pm.insert("k|pipe", "val|with\nnewline");
        pm.insert("alpha", "1");
        pm.insert("beta", "2");

        assert(fs::file_size(tmp.path + "/wal.log") > 0);
        {
            std::ifstream f(tmp.path + "/wal.log", std::ios::binary);
            char magic[4]{};
            f.read(magic, 4);
            assert(magic[0] == '1' && magic[1] == 'L' && magic[2] == 'A' && magic[3] == 'W');
        }

        Page* root = pm.getPage(pm.getTree().getRootPageId());
        assert(root != nullptr && root->getLSN() == 3);

        pm.flushAll();
        assert(fs::file_size(tmp.path + "/wal.log") == 0);
        lsnAfterFirstCheckpoint = pm.getMetadata().checkpointLSN;
        assert(lsnAfterFirstCheckpoint == 3);
    }

    // 2. Restart with monotonic LSNs + uncheckpointed crash ops
    {
        PageManager pm(tmp.path);
        QueryEngine qe(pm.getTree());

        assert(pm.getMetadata().checkpointLSN == lsnAfterFirstCheckpoint);
        assert(pm.getWAL().getNextLSN() == lsnAfterFirstCheckpoint + 1);
        assert(qe.get("k|pipe") == "val|with\nnewline");

        pm.insert("crash_ok_1", "v1"); // LSN 4
        pm.insert("crash_ok_2", "v2"); // LSN 5
        assert(pm.remove("alpha"));    // LSN 6
    }

    // Append torn/partial header bytes to simulate mid-write crash
    {
        std::ofstream corrupt(tmp.path + "/wal.log", std::ios::binary | std::ios::app);
        const char garbage[] = "\x31\x4c\x41\x57\x00\xff\x12\x34\x56\x78";
        corrupt.write(garbage, sizeof(garbage) - 1);
    }

    // 3. Restart after crash: intact WAL entries recover, torn tail ignored, WAL truncated
    {
        PageManager pm(tmp.path);
        QueryEngine qe(pm.getTree());

        assert(qe.get("k|pipe") == "val|with\nnewline");
        assert(qe.get("beta") == "2");
        assert(qe.get("crash_ok_1") == "v1");
        assert(qe.get("crash_ok_2") == "v2");
        assert(!qe.get("alpha").has_value());
        assert(pm.recordCount() == 4);
        assert(fs::file_size(tmp.path + "/wal.log") == 0);
        assert(pm.getMetadata().checkpointLSN == 6);
        assert(pm.getWAL().getNextLSN() == 7);
    }

    // 4. Legacy text WAL normalization & recovery
    {
        TempDir legacyTmp("/tmp/persistx_ctest_legacy_wal");
        {
            std::ofstream txtWal(legacyTmp.path + "/wal.log");
            txtWal << "INSERT|old1|v1\nCHECKPOINT\nINSERT|pending1|pv1\nREMOVE|nonexistent\n";
        }
        PageManager pm(legacyTmp.path);
        QueryEngine qe(pm.getTree());
        assert(!qe.get("old1").has_value());
        assert(qe.get("pending1") == "pv1");
        assert(fs::file_size(legacyTmp.path + "/wal.log") == 0);

        // Appending after legacy WAL must write valid binary WAL1 records
        pm.insert("after_legacy", "ok");
    }

    // 5. WALSyncMode::ON_CHECKPOINT bulk mode + string_view APIs
    {
        TempDir bulkTmp("/tmp/persistx_ctest_wal_bulk");
        {
            PageManager pm(bulkTmp.path, WALSyncMode::ON_CHECKPOINT);
            assert(pm.getWALSyncMode() == WALSyncMode::ON_CHECKPOINT);
            for (int i = 0; i < 50; ++i) {
                pm.insert("bulk_" + std::to_string(i), "val_" + std::to_string(i));
            }
            assert(fs::file_size(bulkTmp.path + "/wal.log") > 0);
            pm.flushAll();
            assert(fs::file_size(bulkTmp.path + "/wal.log") == 0);
            assert(pm.search("bulk_25") == "val_25");
        }
        PageManager pmReopen(bulkTmp.path);
        assert(pmReopen.recordCount() == 50);
        assert(pmReopen.search("bulk_49") == "val_49");
    }

    std::cout << "[PASS] test_wal_recovery\n";
    return 0;
}
