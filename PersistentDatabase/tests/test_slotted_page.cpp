#include <cassert>
#include <iostream>
#include <string>

#include "Page.h"

int main() {
    // 1. Slotted page packs > 64 small records into a single 4 KB page
    {
        Page p(1, PageType::DATA);
        for (int i = 0; i < 150; ++i) {
            assert(p.insert("k" + std::to_string(i), "v" + std::to_string(i)));
        }
        assert(p.getRecordCount() == 150);
        assert(p.getUsedSpace() <= PAGE_SIZE);

        // 2. Deleting a record creates a tombstone without shifting later slot indices
        auto before = p.getRecordAt(100);
        assert(before.has_value());
        assert(p.remove("k10"));
        assert(p.getRecordCount() == 149);
        assert(!p.getRecordAt(10).has_value());

        auto after = p.getRecordAt(100);
        assert(after.has_value());
        assert(after->key == before->key);
        assert(after->value == before->value);

        // 3. Re-inserting reuses tombstone slot and growing value triggers compaction cleanly
        assert(p.insert("k20", std::string(300, 'X')));
        auto k20 = p.getRecordAt(20);
        assert(k20.has_value() && k20->value == std::string(300, 'X'));
        assert(p.search("k100") == "v100");
    }

    // 4. Sorted B+ Tree node operations & binary search
    {
        Page leaf(2, PageType::BTREE_LEAF);
        assert(leaf.btreeInsertSorted("delta", "4"));
        assert(leaf.btreeInsertSorted("alpha", "1"));
        assert(leaf.btreeInsertSorted("charlie", "3"));
        assert(leaf.btreeInsertSorted("bravo", "2"));

        assert(leaf.getSlotCount() == 4);
        assert(leaf.getKeyViewAt(0) == "alpha");
        assert(leaf.getKeyViewAt(1) == "bravo");
        assert(leaf.getKeyViewAt(2) == "charlie");
        assert(leaf.getKeyViewAt(3) == "delta");

        bool wasUpdate = false;
        assert(leaf.btreeInsertSorted("charlie", "333", &wasUpdate));
        assert(wasUpdate);
        assert(leaf.getValueViewAt(2) == "333");

        assert(leaf.btreeLowerBound("bravo") == 1);
        assert(leaf.btreeUpperBound("bravo") == 2);
        assert(leaf.btreeRemoveAt(1));
        assert(leaf.getSlotCount() == 3);
        assert(leaf.getKeyViewAt(1) == "charlie");
    }

    // 5. Page 0 Metadata serialization roundtrip
    {
        Page metaPage;
        metaPage.initMetadata(12, 3, 7, 420);
        DatabaseMetadata meta = metaPage.getMetadata();
        assert(meta.formatVersion == Page::CURRENT_FORMAT_VERSION);
        assert(meta.nextPageId == 12);
        assert(meta.rootPageId == 3);
        assert(meta.freeListHeadPageId == 7);
        assert(meta.recordCount == 420);
    }

    std::cout << "[PASS] test_slotted_page\n";
    return 0;
}
