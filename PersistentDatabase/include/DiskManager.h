#ifndef DISKMANAGER_H
#define DISKMANAGER_H

#include <cstddef>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "Page.h"

class DiskManager {
private:
    std::string Dir;
    std::string dbPath;
    mutable std::fstream dbFile;

    void openOrCreateDbFile();
    void migrateLegacyTextPages();

public:
    DiskManager(const std::string& dir = "data");
    ~DiskManager();

    void writePage(const Page& page);
    bool readPageInto(int pageId, Page& outPage);
    std::optional<Page> readPage(int pageId);
    std::vector<Page> readAllPages();
    void deletePage(int pageId);
    void sync();

    size_t getPageCount() const;
    const std::string& getDbPath() const { return dbPath; }
};

#endif
