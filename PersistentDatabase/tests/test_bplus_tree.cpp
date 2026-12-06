#include <algorithm>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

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

std::string padKey(int n) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "key_%05d", n);
    return std::string(buf);
}

} // namespace

int main() {
    TempDir tmp("/tmp/persistx_ctest_bplus_tree");
    std::map<std::string, std::string> oracle;

    // 1. Multi-level shuffled inserts forcing splits & BufferPool evictions
    {
        PageManager pm(tmp.path);
        QueryEngine qe(pm.getTree());

        std::vector<int> ids(1500);
        for (int i = 0; i < 1500; ++i) ids[i] = i;
        std::mt19937 rng(42);
        std::shuffle(ids.begin(), ids.end(), rng);

        for (int id : ids) {
            std::string k = padKey(id);
            std::string v = "val_" + std::to_string(id) + "_" + std::string(30, 'a' + (id % 26));
            pm.insert(k, v);
            oracle[k] = v;
        }

        assert(pm.recordCount() == 1500);
        assert(pm.getTree().getTreeHeight() >= 2);

        for (const auto& [k, v] : oracle) {
            auto got = qe.get(k);
            assert(got.has_value() && *got == v);
        }
        assert(!qe.get("key_99999").has_value());

        // In-place shrink update & split-inducing large update
        pm.insert("key_00500", "short");
        oracle["key_00500"] = "short";
        pm.insert("key_00501", std::string(2500, 'Q'));
        oracle["key_00501"] = std::string(2500, 'Q');
        assert(pm.recordCount() == 1500);
        assert(qe.get("key_00500") == "short");
        assert(qe.get("key_00501") == std::string(2500, 'Q'));

        // Sorted full scan via leaf chain
        auto all = qe.listAll();
        assert(all.size() == oracle.size());
        size_t idx = 0;
        for (const auto& [k, v] : oracle) {
            assert(all[idx].key == k && all[idx].value == v);
            idx++;
        }

        // Prefix and range queries across leaf boundaries
        auto pref = qe.filterByPrefix("key_004");
        assert(pref.size() == 100);
        for (int i = 0; i < 100; ++i) {
            assert(pref[i].key == padKey(400 + i));
        }

        auto rngRes = qe.rangeQuery("key_00250", "key_00750");
        assert(rngRes.size() == 501);
        assert(rngRes.front().key == "key_00250");
        assert(rngRes.back().key == "key_00750");

        pm.flushAll();
    }

    // 2. Restart directly from persisted B+ Tree, bulk delete (merges/root collapse), and reuse free pages
    {
        PageManager pm(tmp.path);
        QueryEngine qe(pm.getTree());

        assert(pm.recordCount() == 1500);
        assert(qe.get("key_00501") == std::string(2500, 'Q'));

        for (int i = 0; i < 1400; ++i) {
            std::string k = padKey(i);
            assert(pm.remove(k));
            oracle.erase(k);
        }
        assert(!pm.remove("key_00000"));
        assert(pm.recordCount() == 100);
        assert(pm.getTree().getFreeListHeadPageId() != -1);

        int32_t nextBeforeReuse = pm.getTree().getNextPageId();
        for (int i = 0; i < 200; ++i) {
            std::string k = padKey(i);
            std::string v = "reused_" + std::to_string(i);
            pm.insert(k, v);
            oracle[k] = v;
        }
        assert(pm.recordCount() == 300);
        assert(pm.getTree().getNextPageId() == nextBeforeReuse);

        auto all = qe.listAll();
        assert(all.size() == oracle.size());
        size_t idx = 0;
        for (const auto& [k, v] : oracle) {
            assert(all[idx].key == k && all[idx].value == v);
            idx++;
        }

        // 3. CountingBloomFilter checks & rebuild
        assert(pm.getTree().getBloomPageId() >= 0);
        assert(pm.getTree().mayContainKey("key_00010"));
        assert(!pm.getTree().mayContainKey("definitely_missing_key_xyz"));
        assert(pm.remove("key_00010"));
        oracle.erase("key_00010");
        assert(!pm.getTree().mayContainKey("key_00010"));
        qe.rebuild();
        assert(pm.getTree().mayContainKey("key_00011"));
        assert(!qe.get("key_00010").has_value());

        pm.flushAll();
    }

    std::cout << "[PASS] test_bplus_tree\n";
    return 0;
}
