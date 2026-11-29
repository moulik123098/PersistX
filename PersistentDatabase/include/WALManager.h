#ifndef WALMANAGER_H
#define WALMANAGER_H

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

enum class WALOp : uint8_t { INSERT = 0, REMOVE = 1, CHECKPOINT = 2 };

struct WALEntry {
    WALOp op;
    uint64_t lsn;
    std::string key;
    std::string value;
};

class WALManager {
private:
    static constexpr uint32_t WAL_MAGIC = 0x57414C31; // "WAL1"

    struct BinaryWALHeader {
        uint32_t magic;
        uint8_t op;
        uint8_t reserved[3];
        uint64_t lsn;
        uint32_t keyLen;
        uint32_t valLen;
        uint32_t checksum;
        uint32_t pad;
    };

    static_assert(sizeof(BinaryWALHeader) == 32, "BinaryWALHeader must be 32 bytes");

    std::string walPath;
    std::FILE* walFile;
    uint64_t nextLSN;

    void openForAppend();
    void syncFile();
    static uint32_t computeChecksum(uint8_t op,
                                    uint64_t lsn,
                                    const std::string& key,
                                    const std::string& value);
    std::vector<WALEntry> parseFile(bool onlyPending, uint64_t& maxLSNSeen) const;

public:
    WALManager(const std::string& dir = "data", uint64_t minLSN = 1);
    ~WALManager();

    uint64_t append(WALOp op, const std::string& key, const std::string& value = "");
    uint64_t writeCheckpoint();

    std::vector<WALEntry> readPending();
    std::vector<WALEntry> readAll();

    void clear();
    bool hasPendingEntries();

    void ensureMinLSN(uint64_t minLSN);
    uint64_t getNextLSN() const { return nextLSN; }
    const std::string& getWalPath() const { return walPath; }
};

#endif
