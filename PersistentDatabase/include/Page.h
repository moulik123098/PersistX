#ifndef PAGE_H
#define PAGE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "Record.h"

static constexpr size_t PAGE_SIZE = 4096;
static constexpr uint32_t PAGE_MAGIC = 0x50584442; // "PXDB"

enum class PageType : uint16_t {
    FREE = 0,
    DATA = 1,
    METADATA = 2,
    BTREE_INTERNAL = 3,
    BTREE_LEAF = 4,
    BLOOM = 5
};

struct SlottedPageHeader {
    uint32_t magic;
    int32_t pageId;
    uint16_t pageType;
    uint16_t slotCount;
    uint16_t liveCount;
    uint16_t freeSpaceEnd;
    int32_t nextPageId;
    int32_t prevPageId;
    uint64_t lsn;
    uint32_t checksum;
    uint32_t reserved;
};

struct SlotEntry {
    uint16_t offset;
    uint16_t keyLen;
    uint16_t valLen;
    uint16_t flags; // 0 = active, 1 = tombstone
};

struct DatabaseMetadata {
    uint32_t formatVersion;
    int32_t rootPageId;
    int32_t nextPageId;
    int32_t freeListHeadPageId;
    int32_t bloomPageId;
    int32_t reservedMeta;
    uint64_t recordCount;
    uint64_t checkpointLSN;
};

static_assert(sizeof(SlottedPageHeader) == 40, "SlottedPageHeader must be 40 bytes");
static_assert(sizeof(SlotEntry) == 8, "SlotEntry must be 8 bytes");
static_assert(sizeof(SlottedPageHeader) + sizeof(DatabaseMetadata) <= PAGE_SIZE,
              "DatabaseMetadata must fit in Page 0");

class Page {
private:
    alignas(8) std::array<uint8_t, PAGE_SIZE> data{};

    SlottedPageHeader& header();
    const SlottedPageHeader& header() const;

    SlotEntry* slotPtr(size_t index);
    const SlotEntry* slotPtr(size_t index) const;

    size_t slotDirectoryEnd() const;
    size_t activePayloadBytes() const;
    int findSlotIndex(std::string_view key) const;
    int findFreeSlotIndex() const;
    void trimTrailingTombstones();
    void compact();
    std::optional<int> insertInternal(std::string_view key,
                                      std::string_view value,
                                      bool logOutput);

public:
    static constexpr uint16_t SLOT_ACTIVE = 0;
    static constexpr uint16_t SLOT_TOMBSTONE = 1;
    static constexpr uint32_t CURRENT_FORMAT_VERSION = 3;

    Page(int id = -1, PageType type = PageType::DATA);

    void init(int id, PageType type = PageType::DATA);
    bool isValid() const;

    uint32_t computeChecksum() const;
    void updateChecksum();
    bool verifyChecksum() const;

    std::optional<int> insertAndGetSlot(std::string_view key, std::string_view value);
    bool insert(std::string_view key, std::string_view value);
    void loadRecord(std::string_view key, std::string_view value);
    std::optional<std::string> search(std::string_view key) const;
    bool remove(std::string_view key);
    void display() const;

    std::optional<Record> getRecordAt(int slotIndex) const;
    bool canInsert(std::string_view key, std::string_view value) const;

    // Sorted B+ Tree node operations (BTREE_LEAF / BTREE_INTERNAL)
    std::string_view getKeyViewAt(int slotIndex) const;
    std::string_view getValueViewAt(int slotIndex) const;
    int32_t getChildAt(int slotIndex) const;
    int btreeLowerBound(std::string_view key) const;
    int btreeUpperBound(std::string_view key) const;
    bool btreeCanInsert(std::string_view key, std::string_view value) const;
    bool btreeInsertSorted(std::string_view key, std::string_view value, bool* wasUpdate = nullptr);
    bool btreeInsertChild(std::string_view key, int32_t childPageId);
    bool btreeRemoveAt(int slotIndex);
    void btreeUpdateChildAt(int slotIndex, int32_t childPageId);
    void btreeClearEntries();
    int32_t getLeftmostChildPageId() const { return header().prevPageId; }
    void setLeftmostChildPageId(int32_t id) { header().prevPageId = id; }

    // Metadata page helpers (for Page 0 with PageType::METADATA)
    void initMetadata(int32_t nextPageId = 1,
                      int32_t rootPageId = -1,
                      int32_t freeListHeadPageId = -1,
                      uint64_t recordCount = 0,
                      int32_t bloomPageId = -1);
    DatabaseMetadata getMetadata() const;
    void setMetadata(const DatabaseMetadata& meta);

    int getPageId() const { return header().pageId; }
    PageType getPageType() const { return static_cast<PageType>(header().pageType); }
    int32_t getNextPageId() const { return header().nextPageId; }
    int32_t getPrevPageId() const { return header().prevPageId; }
    uint64_t getLSN() const { return header().lsn; }
    void setNextPageId(int32_t id) { header().nextPageId = id; }
    void setPrevPageId(int32_t id) { header().prevPageId = id; }
    void setLSN(uint64_t lsn) { header().lsn = lsn; }

    size_t getUsedSpace() const;
    size_t getFreeSpace() const;
    size_t getContiguousFreeSpace() const;
    size_t getRecordCount() const { return header().liveCount; }
    size_t getSlotCount() const { return header().slotCount; }
    bool isFull() const;

    std::vector<Record> getSlots() const;

    const uint8_t* rawData() const { return data.data(); }
    uint8_t* mutableRawData() { return data.data(); }
};

#endif
