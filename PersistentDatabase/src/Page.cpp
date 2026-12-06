#include "Page.h"

#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <utility>

Page::Page(int id, PageType type) {
    init(id, type);
}

void Page::init(int id, PageType type) {
    data.fill(0);
    auto& h = header();
    h.magic = PAGE_MAGIC;
    h.pageId = id;
    h.pageType = static_cast<uint16_t>(type);
    h.slotCount = 0;
    h.liveCount = 0;
    h.freeSpaceEnd = static_cast<uint16_t>(PAGE_SIZE);
    h.nextPageId = -1;
    h.prevPageId = -1;
    h.lsn = 0;
    h.checksum = 0;
    h.reserved = 0;
}

bool Page::isValid() const {
    const auto& h = header();
    if (h.magic != PAGE_MAGIC ||
        h.pageType == static_cast<uint16_t>(PageType::FREE) ||
        h.freeSpaceEnd > PAGE_SIZE) {
        return false;
    }
    if (h.pageType == static_cast<uint16_t>(PageType::METADATA) ||
        h.pageType == static_cast<uint16_t>(PageType::BLOOM)) {
        return true;
    }
    return slotDirectoryEnd() <= h.freeSpaceEnd;
}

uint32_t Page::computeChecksum() const {
    uint32_t hash = 2166136261u;
    const size_t csumOffset = offsetof(SlottedPageHeader, checksum);
    const size_t csumEnd = csumOffset + sizeof(uint32_t);

    for (size_t i = 0; i < PAGE_SIZE; ++i) {
        uint8_t byte = (i >= csumOffset && i < csumEnd) ? 0u : data[i];
        hash ^= byte;
        hash *= 16777619u;
    }
    return hash;
}

void Page::updateChecksum() {
    header().checksum = computeChecksum();
}

bool Page::verifyChecksum() const {
    return header().checksum == computeChecksum();
}

SlottedPageHeader& Page::header() {
    return *reinterpret_cast<SlottedPageHeader*>(data.data());
}

const SlottedPageHeader& Page::header() const {
    return *reinterpret_cast<const SlottedPageHeader*>(data.data());
}

SlotEntry* Page::slotPtr(size_t index) {
    return reinterpret_cast<SlotEntry*>(data.data() + sizeof(SlottedPageHeader)) + index;
}

const SlotEntry* Page::slotPtr(size_t index) const {
    return reinterpret_cast<const SlotEntry*>(data.data() + sizeof(SlottedPageHeader)) + index;
}

size_t Page::slotDirectoryEnd() const {
    return sizeof(SlottedPageHeader) + static_cast<size_t>(header().slotCount) * sizeof(SlotEntry);
}

size_t Page::activePayloadBytes() const {
    size_t total = 0;
    const uint16_t count = header().slotCount;
    for (uint16_t i = 0; i < count; ++i) {
        const SlotEntry* s = slotPtr(i);
        if (s->flags == SLOT_ACTIVE) {
            total += static_cast<size_t>(s->keyLen) + static_cast<size_t>(s->valLen);
        }
    }
    return total;
}

size_t Page::getContiguousFreeSpace() const {
    size_t dirEnd = slotDirectoryEnd();
    size_t freeEnd = header().freeSpaceEnd;
    return freeEnd > dirEnd ? (freeEnd - dirEnd) : 0;
}

size_t Page::getFreeSpace() const {
    size_t used = slotDirectoryEnd() + activePayloadBytes();
    return PAGE_SIZE > used ? (PAGE_SIZE - used) : 0;
}

size_t Page::getUsedSpace() const {
    return PAGE_SIZE - getFreeSpace();
}

bool Page::isFull() const {
    // Consider a page full if even a minimal key/value entry cannot fit with a slot header.
    constexpr size_t minEntryBytes = sizeof(SlotEntry) + 2;
    return getFreeSpace() < minEntryBytes;
}

int Page::findSlotIndex(std::string_view key) const {
    const uint16_t count = header().slotCount;
    for (uint16_t i = 0; i < count; ++i) {
        const SlotEntry* s = slotPtr(i);
        if (s->flags != SLOT_ACTIVE || s->keyLen != key.size()) {
            continue;
        }
        if (std::memcmp(data.data() + s->offset, key.data(), s->keyLen) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int Page::findFreeSlotIndex() const {
    const uint16_t count = header().slotCount;
    for (uint16_t i = 0; i < count; ++i) {
        if (slotPtr(i)->flags == SLOT_TOMBSTONE) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void Page::trimTrailingTombstones() {
    auto& h = header();
    while (h.slotCount > 0 && slotPtr(h.slotCount - 1)->flags == SLOT_TOMBSTONE) {
        h.slotCount--;
    }
}

void Page::compact() {
    alignas(8) std::array<uint8_t, PAGE_SIZE> temp{};
    std::memcpy(temp.data(), data.data(), slotDirectoryEnd());

    uint16_t writeEnd = static_cast<uint16_t>(PAGE_SIZE);
    const uint16_t count = header().slotCount;
    SlotEntry* tempSlots = reinterpret_cast<SlotEntry*>(temp.data() + sizeof(SlottedPageHeader));

    for (uint16_t i = 0; i < count; ++i) {
        if (tempSlots[i].flags != SLOT_ACTIVE) {
            tempSlots[i].offset = 0;
            continue;
        }
        uint16_t recSize = static_cast<uint16_t>(tempSlots[i].keyLen + tempSlots[i].valLen);
        writeEnd = static_cast<uint16_t>(writeEnd - recSize);
        std::memcpy(temp.data() + writeEnd, data.data() + tempSlots[i].offset, recSize);
        tempSlots[i].offset = writeEnd;
    }

    auto* tempHeader = reinterpret_cast<SlottedPageHeader*>(temp.data());
    tempHeader->freeSpaceEnd = writeEnd;
    data = temp;
}

bool Page::canInsert(std::string_view key, std::string_view value) const {
    if (key.size() > std::numeric_limits<uint16_t>::max() ||
        value.size() > std::numeric_limits<uint16_t>::max()) {
        return false;
    }
    size_t payloadNeeded = key.size() + value.size();
    if (sizeof(SlottedPageHeader) + payloadNeeded + sizeof(SlotEntry) > PAGE_SIZE) {
        return false;
    }

    int existingSlot = findSlotIndex(key);
    if (existingSlot >= 0) {
        const SlotEntry* s = slotPtr(static_cast<size_t>(existingSlot));
        if (value.size() <= s->valLen) {
            return true; // Fits in-place
        }
        size_t reclaimable = static_cast<size_t>(s->keyLen) + static_cast<size_t>(s->valLen);
        return getFreeSpace() + reclaimable >= payloadNeeded;
    }

    bool hasTombstone = findFreeSlotIndex() >= 0;
    size_t slotOverhead = hasTombstone ? 0 : sizeof(SlotEntry);
    return getFreeSpace() >= payloadNeeded + slotOverhead;
}

std::optional<int> Page::insertInternal(std::string_view key,
                                        std::string_view value,
                                        bool logOutput) {
    if (!canInsert(key, value)) {
        if (logOutput) {
            std::cout << "[PAGE FULL] Cannot insert \"" << key << "\". No space left.\n";
        }
        return std::nullopt;
    }

    const uint16_t keyLen = static_cast<uint16_t>(key.size());
    const uint16_t valLen = static_cast<uint16_t>(value.size());
    const size_t payloadNeeded = static_cast<size_t>(keyLen) + static_cast<size_t>(valLen);

    int existingSlot = findSlotIndex(key);
    if (existingSlot >= 0) {
        SlotEntry* s = slotPtr(static_cast<size_t>(existingSlot));
        if (valLen <= s->valLen) {
            std::memcpy(data.data() + s->offset + s->keyLen, value.data(), valLen);
            s->valLen = valLen;
            if (logOutput) {
                std::cout << "[PAGE UPDATE] Key \"" << key << "\" updated to \"" << value << "\"\n";
            }
            return existingSlot;
        }

        s->flags = SLOT_TOMBSTONE;
        if (getContiguousFreeSpace() < payloadNeeded) {
            compact();
            s = slotPtr(static_cast<size_t>(existingSlot));
        }

        auto& h = header();
        uint16_t newOffset = static_cast<uint16_t>(h.freeSpaceEnd - payloadNeeded);
        std::memcpy(data.data() + newOffset, key.data(), keyLen);
        std::memcpy(data.data() + newOffset + keyLen, value.data(), valLen);
        h.freeSpaceEnd = newOffset;

        s->offset = newOffset;
        s->keyLen = keyLen;
        s->valLen = valLen;
        s->flags = SLOT_ACTIVE;

        if (logOutput) {
            std::cout << "[PAGE UPDATE] Key \"" << key << "\" updated to \"" << value << "\"\n";
        }
        return existingSlot;
    }

    int targetSlot = findFreeSlotIndex();
    size_t slotOverhead = (targetSlot >= 0) ? 0 : sizeof(SlotEntry);

    if (getContiguousFreeSpace() < payloadNeeded + slotOverhead) {
        compact();
        targetSlot = findFreeSlotIndex();
        slotOverhead = (targetSlot >= 0) ? 0 : sizeof(SlotEntry);
    }

    if (getContiguousFreeSpace() < payloadNeeded + slotOverhead) {
        if (logOutput) {
            std::cout << "[PAGE FULL] Cannot insert \"" << key << "\". No space left.\n";
        }
        return std::nullopt;
    }

    auto& h = header();
    if (targetSlot < 0) {
        targetSlot = static_cast<int>(h.slotCount);
        h.slotCount++;
    }

    uint16_t newOffset = static_cast<uint16_t>(h.freeSpaceEnd - payloadNeeded);
    std::memcpy(data.data() + newOffset, key.data(), keyLen);
    std::memcpy(data.data() + newOffset + keyLen, value.data(), valLen);
    h.freeSpaceEnd = newOffset;
    h.liveCount++;

    SlotEntry* s = slotPtr(static_cast<size_t>(targetSlot));
    s->offset = newOffset;
    s->keyLen = keyLen;
    s->valLen = valLen;
    s->flags = SLOT_ACTIVE;

    if (logOutput) {
        std::cout << "[PAGE INSERT] Key \"" << key << "\" = \"" << value << "\""
                  << " | Used: " << getUsedSpace() << "/" << PAGE_SIZE << " bytes\n";
    }
    return targetSlot;
}

std::optional<int> Page::insertAndGetSlot(std::string_view key, std::string_view value) {
    return insertInternal(key, value, true);
}

bool Page::insert(std::string_view key, std::string_view value) {
    return insertInternal(key, value, true).has_value();
}

void Page::loadRecord(std::string_view key, std::string_view value) {
    insertInternal(key, value, false);
}

std::optional<std::string> Page::search(std::string_view key) const {
    int idx = findSlotIndex(key);
    if (idx < 0) return std::nullopt;
    const SlotEntry* s = slotPtr(static_cast<size_t>(idx));
    return std::string(reinterpret_cast<const char*>(data.data() + s->offset + s->keyLen), s->valLen);
}

bool Page::remove(std::string_view key) {
    int idx = findSlotIndex(key);
    if (idx < 0) {
        std::cout << "[PAGE REMOVE] Key \"" << key << "\" not found.\n";
        return false;
    }

    SlotEntry* s = slotPtr(static_cast<size_t>(idx));
    s->flags = SLOT_TOMBSTONE;
    s->offset = 0;
    s->keyLen = 0;
    s->valLen = 0;

    auto& h = header();
    if (h.liveCount > 0) h.liveCount--;
    trimTrailingTombstones();

    std::cout << "[PAGE REMOVE] Key \"" << key << "\" deleted."
              << " | Used: " << getUsedSpace() << "/" << PAGE_SIZE << " bytes\n";
    return true;
}

std::optional<Record> Page::getRecordAt(int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= static_cast<int>(header().slotCount)) {
        return std::nullopt;
    }
    const SlotEntry* s = slotPtr(static_cast<size_t>(slotIndex));
    if (s->flags != SLOT_ACTIVE) return std::nullopt;

    const char* base = reinterpret_cast<const char*>(data.data() + s->offset);
    return Record{
        std::string(base, s->keyLen),
        std::string(base + s->keyLen, s->valLen)
    };
}

std::vector<Record> Page::getSlots() const {
    std::vector<Record> records;
    records.reserve(header().liveCount);
    const uint16_t count = header().slotCount;
    for (uint16_t i = 0; i < count; ++i) {
        if (auto rec = getRecordAt(static_cast<int>(i))) {
            records.push_back(std::move(*rec));
        }
    }
    return records;
}

void Page::initMetadata(int32_t nextPageId,
                        int32_t rootPageId,
                        int32_t freeListHeadPageId,
                        uint64_t recordCount,
                        int32_t bloomPageId) {
    init(0, PageType::METADATA);
    DatabaseMetadata meta{
        CURRENT_FORMAT_VERSION,
        rootPageId,
        nextPageId,
        freeListHeadPageId,
        bloomPageId,
        0,
        recordCount,
        0
    };
    setMetadata(meta);
}

DatabaseMetadata Page::getMetadata() const {
    DatabaseMetadata meta{};
    std::memcpy(&meta, data.data() + sizeof(SlottedPageHeader), sizeof(DatabaseMetadata));
    return meta;
}

void Page::setMetadata(const DatabaseMetadata& meta) {
    std::memcpy(data.data() + sizeof(SlottedPageHeader), &meta, sizeof(DatabaseMetadata));
}

void Page::display() const {
    const auto& h = header();
    const char* typeStr = "DATA";
    if (h.pageType == static_cast<uint16_t>(PageType::BTREE_INTERNAL)) typeStr = "BTREE_INTERNAL";
    else if (h.pageType == static_cast<uint16_t>(PageType::BTREE_LEAF)) typeStr = "BTREE_LEAF";
    else if (h.pageType == static_cast<uint16_t>(PageType::METADATA)) typeStr = "METADATA";
    else if (h.pageType == static_cast<uint16_t>(PageType::BLOOM)) typeStr = "BLOOM";
    else if (h.pageType == static_cast<uint16_t>(PageType::FREE)) typeStr = "FREE";

    std::cout << "  [Page " << h.pageId << " | " << typeStr << "] "
              << h.liveCount << " records (" << h.slotCount << " slots) | "
              << getUsedSpace() << "/" << PAGE_SIZE << " bytes used | "
              << getFreeSpace() << " bytes free\n";
    std::cout << "  " << std::string(40, '-') << "\n";
    if (h.liveCount == 0) {
        std::cout << "  (empty)\n";
        return;
    }
    for (uint16_t i = 0; i < h.slotCount; ++i) {
        if (h.pageType == static_cast<uint16_t>(PageType::BTREE_INTERNAL)) {
            std::cout << "  [" << std::setw(2) << i << "] "
                      << std::setw(16) << std::left << getKeyViewAt(static_cast<int>(i))
                      << " -> child page " << getChildAt(static_cast<int>(i)) << "\n";
            continue;
        }
        auto rec = getRecordAt(static_cast<int>(i));
        if (!rec) continue;
        std::cout << "  [" << std::setw(2) << i << "] "
                  << std::setw(16) << std::left << rec->key
                  << " => " << rec->value << "\n";
    }
}

std::string_view Page::getKeyViewAt(int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= static_cast<int>(header().slotCount)) {
        return {};
    }
    const SlotEntry* s = slotPtr(static_cast<size_t>(slotIndex));
    if (s->flags != SLOT_ACTIVE) return {};
    return std::string_view(reinterpret_cast<const char*>(data.data() + s->offset), s->keyLen);
}

std::string_view Page::getValueViewAt(int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= static_cast<int>(header().slotCount)) {
        return {};
    }
    const SlotEntry* s = slotPtr(static_cast<size_t>(slotIndex));
    if (s->flags != SLOT_ACTIVE) return {};
    return std::string_view(reinterpret_cast<const char*>(data.data() + s->offset + s->keyLen), s->valLen);
}

int32_t Page::getChildAt(int slotIndex) const {
    std::string_view val = getValueViewAt(slotIndex);
    int32_t childId = -1;
    if (val.size() == sizeof(int32_t)) {
        std::memcpy(&childId, val.data(), sizeof(int32_t));
    }
    return childId;
}

int Page::btreeLowerBound(std::string_view key) const {
    int lo = 0;
    int hi = static_cast<int>(header().slotCount);
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (getKeyViewAt(mid) < key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

int Page::btreeUpperBound(std::string_view key) const {
    int lo = 0;
    int hi = static_cast<int>(header().slotCount);
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (getKeyViewAt(mid) <= key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

bool Page::btreeCanInsert(std::string_view key, std::string_view value) const {
    if (key.size() > std::numeric_limits<uint16_t>::max() ||
        value.size() > std::numeric_limits<uint16_t>::max()) {
        return false;
    }
    size_t payloadNeeded = key.size() + value.size();
    if (sizeof(SlottedPageHeader) + payloadNeeded + sizeof(SlotEntry) > PAGE_SIZE) {
        return false;
    }

    int idx = btreeLowerBound(key);
    if (idx < static_cast<int>(header().slotCount) && getKeyViewAt(idx) == key) {
        const SlotEntry* s = slotPtr(static_cast<size_t>(idx));
        if (value.size() <= s->valLen) {
            return true;
        }
        size_t reclaimable = static_cast<size_t>(s->keyLen) + static_cast<size_t>(s->valLen);
        return getFreeSpace() + reclaimable >= payloadNeeded;
    }

    return getFreeSpace() >= payloadNeeded + sizeof(SlotEntry);
}

bool Page::btreeInsertSorted(std::string_view key, std::string_view value, bool* wasUpdate) {
    if (wasUpdate) *wasUpdate = false;
    if (!btreeCanInsert(key, value)) {
        return false;
    }

    const uint16_t keyLen = static_cast<uint16_t>(key.size());
    const uint16_t valLen = static_cast<uint16_t>(value.size());
    const size_t payloadNeeded = static_cast<size_t>(keyLen) + static_cast<size_t>(valLen);

    int pos = btreeLowerBound(key);
    if (pos < static_cast<int>(header().slotCount) && getKeyViewAt(pos) == key) {
        if (wasUpdate) *wasUpdate = true;
        SlotEntry* s = slotPtr(static_cast<size_t>(pos));
        if (valLen <= s->valLen) {
            std::memcpy(data.data() + s->offset + s->keyLen, value.data(), valLen);
            s->valLen = valLen;
            return true;
        }

        s->flags = SLOT_TOMBSTONE;
        if (getContiguousFreeSpace() < payloadNeeded) {
            compact();
            s = slotPtr(static_cast<size_t>(pos));
        }

        auto& h = header();
        uint16_t newOffset = static_cast<uint16_t>(h.freeSpaceEnd - payloadNeeded);
        std::memcpy(data.data() + newOffset, key.data(), keyLen);
        std::memcpy(data.data() + newOffset + keyLen, value.data(), valLen);
        h.freeSpaceEnd = newOffset;

        s->offset = newOffset;
        s->keyLen = keyLen;
        s->valLen = valLen;
        s->flags = SLOT_ACTIVE;
        return true;
    }

    if (getContiguousFreeSpace() < payloadNeeded + sizeof(SlotEntry)) {
        compact();
    }

    auto& h = header();
    const uint16_t oldCount = h.slotCount;
    if (pos < static_cast<int>(oldCount)) {
        std::memmove(slotPtr(static_cast<size_t>(pos + 1)),
                     slotPtr(static_cast<size_t>(pos)),
                     static_cast<size_t>(oldCount - pos) * sizeof(SlotEntry));
    }
    h.slotCount++;
    h.liveCount++;

    uint16_t newOffset = static_cast<uint16_t>(h.freeSpaceEnd - payloadNeeded);
    std::memcpy(data.data() + newOffset, key.data(), keyLen);
    std::memcpy(data.data() + newOffset + keyLen, value.data(), valLen);
    h.freeSpaceEnd = newOffset;

    SlotEntry* s = slotPtr(static_cast<size_t>(pos));
    s->offset = newOffset;
    s->keyLen = keyLen;
    s->valLen = valLen;
    s->flags = SLOT_ACTIVE;
    return true;
}

bool Page::btreeInsertChild(std::string_view key, int32_t childPageId) {
    char buf[sizeof(int32_t)];
    std::memcpy(buf, &childPageId, sizeof(int32_t));
    return btreeInsertSorted(key, std::string_view(buf, sizeof(int32_t)));
}

void Page::btreeUpdateChildAt(int slotIndex, int32_t childPageId) {
    if (slotIndex < 0 || slotIndex >= static_cast<int>(header().slotCount)) return;
    SlotEntry* s = slotPtr(static_cast<size_t>(slotIndex));
    if (s->flags == SLOT_ACTIVE && s->valLen == sizeof(int32_t)) {
        std::memcpy(data.data() + s->offset + s->keyLen, &childPageId, sizeof(int32_t));
    }
}

bool Page::btreeRemoveAt(int slotIndex) {
    auto& h = header();
    if (slotIndex < 0 || slotIndex >= static_cast<int>(h.slotCount)) {
        return false;
    }
    const uint16_t count = h.slotCount;
    if (slotIndex + 1 < static_cast<int>(count)) {
        std::memmove(slotPtr(static_cast<size_t>(slotIndex)),
                     slotPtr(static_cast<size_t>(slotIndex + 1)),
                     static_cast<size_t>(count - slotIndex - 1) * sizeof(SlotEntry));
    }
    h.slotCount--;
    if (h.liveCount > 0) h.liveCount--;
    return true;
}

void Page::btreeClearEntries() {
    auto& h = header();
    h.slotCount = 0;
    h.liveCount = 0;
    h.freeSpaceEnd = static_cast<uint16_t>(PAGE_SIZE);
}
