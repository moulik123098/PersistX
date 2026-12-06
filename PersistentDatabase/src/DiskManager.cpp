#include "DiskManager.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <iostream>

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

DiskManager::DiskManager(const std::string& dir)
    : Dir(dir), dbPath(dir + "/persistx.db") {
    if (!fs::exists(Dir)) {
        fs::create_directories(Dir);
        std::cout << "[DISK] Created data directory: " << Dir << "\n";
    }
    openOrCreateDbFile();
}

DiskManager::~DiskManager() {
    if (dbFile.is_open()) {
        dbFile.flush();
        dbFile.close();
    }
}

void DiskManager::openOrCreateDbFile() {
    bool isNewFile = !fs::exists(dbPath);
    if (isNewFile) {
        std::ofstream createFile(dbPath, std::ios::binary);
        if (!createFile.is_open()) {
            std::cerr << "[DISK ERROR] Could not create database file: " << dbPath << "\n";
            return;
        }
    }

    dbFile.open(dbPath, std::ios::in | std::ios::out | std::ios::binary);
    if (!dbFile.is_open()) {
        std::cerr << "[DISK ERROR] Could not open database file: " << dbPath << "\n";
        return;
    }

    if (isNewFile) {
        migrateLegacyTextPages();
    }
}

void DiskManager::migrateLegacyTextPages() {
    std::vector<fs::path> legacyFiles;
    for (const auto& entry : fs::directory_iterator(Dir)) {
        const auto& path = entry.path();
        if (path.extension() == ".txt" && path.filename().string().rfind("page_", 0) == 0) {
            legacyFiles.push_back(path);
        }
    }
    if (legacyFiles.empty()) return;

    std::sort(legacyFiles.begin(), legacyFiles.end());
    size_t migratedPages = 0;
    uint64_t totalRecords = 0;
    int32_t maxDataPageId = 0;

    for (const auto& filePath : legacyFiles) {
        std::ifstream file(filePath);
        if (!file.is_open()) continue;

        std::string line;
        if (!std::getline(file, line)) continue;

        int legacyId = -1;
        try {
            legacyId = std::stoi(line);
        } catch (...) {
            continue;
        }
        if (legacyId < 0) continue;

        // Reserve Page 0 for METADATA; shift legacy data page IDs by +1.
        int32_t targetPageId = static_cast<int32_t>(legacyId + 1);
        if (targetPageId <= maxDataPageId) {
            targetPageId = maxDataPageId + 1;
        }
        maxDataPageId = targetPageId;

        Page page(targetPageId, PageType::DATA);
        while (std::getline(file, line)) {
            size_t delimiter = line.find('|');
            if (delimiter == std::string::npos) continue;
            std::string key = line.substr(0, delimiter);
            std::string val = line.substr(delimiter + 1);
            if (!page.canInsert(key, val)) {
                writePage(page);
                migratedPages++;
                maxDataPageId++;
                page.init(maxDataPageId, PageType::DATA);
            }
            page.loadRecord(key, val);
            totalRecords++;
        }

        writePage(page);
        migratedPages++;
    }

    if (migratedPages > 0) {
        Page metaPage;
        metaPage.initMetadata(maxDataPageId + 1, -1, -1, totalRecords);
        writePage(metaPage);
        std::cout << "[DISK] Migrated " << migratedPages
                  << " legacy text page(s) (" << totalRecords
                  << " records) into " << dbPath << "\n";
    }
}

size_t DiskManager::getPageCount() const {
    if (!fs::exists(dbPath)) return 0;
    std::error_code ec;
    uintmax_t size = fs::file_size(dbPath, ec);
    if (ec) return 0;
    return static_cast<size_t>(size / PAGE_SIZE);
}

void DiskManager::writePage(const Page& page) {
    int pageId = page.getPageId();
    if (pageId < 0) {
        std::cerr << "[DISK ERROR] Invalid negative pageId: " << pageId << "\n";
        return;
    }
    if (!dbFile.is_open()) {
        std::cerr << "[DISK ERROR] Database file is not open: " << dbPath << "\n";
        return;
    }

    std::streamoff targetOffset = static_cast<std::streamoff>(pageId) * PAGE_SIZE;

    std::error_code ec;
    uintmax_t currentSize = fs::file_size(dbPath, ec);
    if (!ec && currentSize < static_cast<uintmax_t>(targetOffset)) {
        std::array<char, PAGE_SIZE> emptyPage{};
        dbFile.clear();
        dbFile.seekp(static_cast<std::streamoff>(currentSize), std::ios::beg);
        uintmax_t remaining = static_cast<uintmax_t>(targetOffset) - currentSize;
        while (remaining > 0) {
            size_t chunk = static_cast<size_t>(std::min<uintmax_t>(remaining, PAGE_SIZE));
            dbFile.write(emptyPage.data(), static_cast<std::streamsize>(chunk));
            remaining -= chunk;
        }
    }

    Page outPage = page;
    outPage.updateChecksum();

    dbFile.clear();
    dbFile.seekp(targetOffset, std::ios::beg);
    dbFile.write(reinterpret_cast<const char*>(outPage.rawData()), PAGE_SIZE);
    dbFile.flush();

    if (!dbFile) {
        std::cerr << "[DISK ERROR] Failed writing page " << pageId << " to " << dbPath << "\n";
        return;
    }

    std::cout << "[DISK] Wrote page " << pageId
              << " (" << page.getRecordCount() << " records, " << PAGE_SIZE << " bytes) to "
              << dbPath << "\n";
}

bool DiskManager::readPageInto(int pageId, Page& outPage) {
    if (pageId < 0 || !dbFile.is_open()) return false;

    std::error_code ec;
    uintmax_t fileSize = fs::file_size(dbPath, ec);
    uintmax_t requiredSize = static_cast<uintmax_t>(pageId + 1) * PAGE_SIZE;
    if (ec || fileSize < requiredSize) return false;

    dbFile.clear();
    dbFile.seekg(static_cast<std::streamoff>(pageId) * PAGE_SIZE, std::ios::beg);
    dbFile.read(reinterpret_cast<char*>(outPage.mutableRawData()), PAGE_SIZE);
    if (dbFile.gcount() != static_cast<std::streamsize>(PAGE_SIZE)) {
        return false;
    }

    if (!outPage.isValid() || outPage.getPageId() != pageId) {
        return false;
    }

    if (!outPage.verifyChecksum()) {
        std::cerr << "[DISK ERROR] Checksum mismatch on page " << pageId
                  << " in " << dbPath << "\n";
        return false;
    }

    std::cout << "[DISK] Read page " << pageId
              << " (" << outPage.getRecordCount() << " records) from "
              << dbPath << "\n";
    return true;
}

std::optional<Page> DiskManager::readPage(int pageId) {
    Page page;
    if (!readPageInto(pageId, page)) {
        return std::nullopt;
    }
    return page;
}

std::vector<Page> DiskManager::readAllPages() {
    std::vector<Page> pages;
    size_t totalPages = getPageCount();
    pages.reserve(totalPages);

    for (size_t id = 0; id < totalPages; ++id) {
        if (auto page = readPage(static_cast<int>(id))) {
            if (page->getPageType() == PageType::DATA) {
                pages.push_back(std::move(*page));
            }
        }
    }
    return pages;
}

void DiskManager::deletePage(int pageId) {
    if (pageId < 0 || !dbFile.is_open()) return;

    std::error_code ec;
    uintmax_t fileSize = fs::file_size(dbPath, ec);
    uintmax_t requiredSize = static_cast<uintmax_t>(pageId + 1) * PAGE_SIZE;
    if (ec || fileSize < requiredSize) return;

    std::array<char, PAGE_SIZE> zeroPage{};
    dbFile.clear();
    dbFile.seekp(static_cast<std::streamoff>(pageId) * PAGE_SIZE, std::ios::beg);
    dbFile.write(zeroPage.data(), PAGE_SIZE);
    dbFile.flush();

    std::cout << "[DISK] Deleted page slot " << pageId << " in " << dbPath << "\n";
}

void DiskManager::sync() {
    if (dbFile.is_open()) {
        dbFile.flush();
    }
#ifdef _WIN32
    int fd = _open(dbPath.c_str(), _O_RDWR | _O_BINARY);
    if (fd >= 0) {
        _commit(fd);
        _close(fd);
    }
#else
    int fd = ::open(dbPath.c_str(), O_RDWR);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#endif
}
