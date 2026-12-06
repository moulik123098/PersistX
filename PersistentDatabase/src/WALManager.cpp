#include "WALManager.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace fs = std::filesystem;

WALManager::WALManager(const std::string& dir, uint64_t minLSN, WALSyncMode mode)
    : walPath(dir + "/wal.log"),
      walFile(nullptr),
      nextLSN(minLSN > 0 ? minLSN : 1),
      syncMode(mode) {
    if (!fs::exists(dir)) {
        fs::create_directories(dir);
    }

    // If wal.log exists in legacy text format, normalize pending entries into binary WAL1
    // before appending new binary records so the file never mixes text and binary formats.
    if (fs::exists(walPath)) {
        std::error_code ec;
        uintmax_t sz = fs::file_size(walPath, ec);
        if (!ec && sz > 0) {
            uint32_t firstWord = 0;
            {
                std::ifstream check(walPath, std::ios::binary);
                if (sz >= sizeof(uint32_t)) {
                    check.read(reinterpret_cast<char*>(&firstWord), sizeof(firstWord));
                }
            }
            if (firstWord != WAL_MAGIC) {
                uint64_t dummyMax = 0;
                auto legacyPending = parseFile(true, dummyMax);
                clear();
                for (const auto& entry : legacyPending) {
                    append(entry.op, entry.key, entry.value);
                }
            }
        }
    }

    uint64_t maxSeen = 0;
    parseFile(false, maxSeen);
    if (maxSeen >= nextLSN) {
        nextLSN = maxSeen + 1;
    }
    openForAppend();
}

WALManager::~WALManager() {
    if (walFile) {
        syncFile();
        std::fclose(walFile);
        walFile = nullptr;
    }
}

void WALManager::openForAppend() {
    if (walFile) {
        std::fclose(walFile);
        walFile = nullptr;
    }
    walFile = std::fopen(walPath.c_str(), "ab");
    if (!walFile) {
        std::cerr << "[WAL ERROR] Cannot open " << walPath << " for append.\n";
    }
}

void WALManager::syncFile() {
    if (!walFile) return;
    std::fflush(walFile);
#ifdef _WIN32
    _commit(_fileno(walFile));
#else
    ::fsync(fileno(walFile));
#endif
}

uint32_t WALManager::computeChecksum(uint8_t op,
                                     uint64_t lsn,
                                     std::string_view key,
                                     std::string_view value) {
    // 32-bit FNV-1a over record fields
    uint32_t hash = 2166136261u;
    auto feedBytes = [&](const void* ptr, size_t len) {
        const auto* bytes = static_cast<const uint8_t*>(ptr);
        for (size_t i = 0; i < len; ++i) {
            hash ^= bytes[i];
            hash *= 16777619u;
        }
    };

    uint32_t kLen = static_cast<uint32_t>(key.size());
    uint32_t vLen = static_cast<uint32_t>(value.size());
    feedBytes(&op, sizeof(op));
    feedBytes(&lsn, sizeof(lsn));
    feedBytes(&kLen, sizeof(kLen));
    feedBytes(&vLen, sizeof(vLen));
    if (!key.empty()) feedBytes(key.data(), key.size());
    if (!value.empty()) feedBytes(value.data(), value.size());
    return hash;
}

uint64_t WALManager::append(WALOp op, std::string_view key, std::string_view value) {
    if (!walFile) {
        openForAppend();
        if (!walFile) return 0;
    }

    uint64_t lsn = nextLSN++;
    const uint32_t kLen = static_cast<uint32_t>(key.size());
    const uint32_t vLen = static_cast<uint32_t>(value.size());

    BinaryWALHeader hdr{};
    hdr.magic = WAL_MAGIC;
    hdr.op = static_cast<uint8_t>(op);
    hdr.lsn = lsn;
    hdr.keyLen = kLen;
    hdr.valLen = vLen;
    hdr.checksum = computeChecksum(hdr.op, lsn, key, value);
    hdr.pad = 0;

    std::fwrite(&hdr, sizeof(hdr), 1, walFile);
    if (kLen > 0) std::fwrite(key.data(), 1, kLen, walFile);
    if (vLen > 0) std::fwrite(value.data(), 1, vLen, walFile);

    if (syncMode == WALSyncMode::ALWAYS || op == WALOp::CHECKPOINT) {
        syncFile();
    } else {
        std::fflush(walFile);
    }

    if (op == WALOp::CHECKPOINT) {
        std::cout << "[WAL] Checkpoint written (LSN=" << lsn
                  << ") — all prior ops are durable.\n";
    } else {
        std::cout << "[WAL] Logged "
                  << (op == WALOp::INSERT ? "INSERT" : "REMOVE")
                  << " LSN=" << lsn << " key=\"" << key << "\"\n";
    }
    return lsn;
}

uint64_t WALManager::writeCheckpoint() {
    return append(WALOp::CHECKPOINT, "", "");
}

std::vector<WALEntry> WALManager::parseFile(bool onlyPending, uint64_t& maxLSNSeen) const {
    std::vector<WALEntry> entries;
    maxLSNSeen = 0;

    if (!fs::exists(walPath)) return entries;
    std::error_code ec;
    uintmax_t fileSize = fs::file_size(walPath, ec);
    if (ec || fileSize == 0) return entries;

    if (walFile) {
        std::fflush(walFile);
    }

    std::ifstream file(walPath, std::ios::binary);
    if (!file.is_open()) return entries;

    uint32_t firstWord = 0;
    if (fileSize >= sizeof(uint32_t)) {
        file.read(reinterpret_cast<char*>(&firstWord), sizeof(firstWord));
        file.seekg(0, std::ios::beg);
    }

    if (firstWord == WAL_MAGIC) {
        // Binary WAL1 format
        while (file.good()) {
            BinaryWALHeader hdr{};
            file.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
            if (file.gcount() == 0) break;
            if (file.gcount() != static_cast<std::streamsize>(sizeof(hdr))) {
                std::cerr << "[WAL WARNING] Truncated binary WAL header at tail; ignoring.\n";
                break;
            }
            if (hdr.magic != WAL_MAGIC || hdr.op > static_cast<uint8_t>(WALOp::CHECKPOINT) ||
                hdr.keyLen > 65536 || hdr.valLen > 65536) {
                std::cerr << "[WAL WARNING] Invalid WAL record header at tail; ignoring.\n";
                break;
            }

            std::string key(hdr.keyLen, '\0');
            if (hdr.keyLen > 0) {
                file.read(key.data(), static_cast<std::streamsize>(hdr.keyLen));
                if (file.gcount() != static_cast<std::streamsize>(hdr.keyLen)) {
                    std::cerr << "[WAL WARNING] Truncated WAL key at tail; ignoring.\n";
                    break;
                }
            }

            std::string value(hdr.valLen, '\0');
            if (hdr.valLen > 0) {
                file.read(value.data(), static_cast<std::streamsize>(hdr.valLen));
                if (file.gcount() != static_cast<std::streamsize>(hdr.valLen)) {
                    std::cerr << "[WAL WARNING] Truncated WAL value at tail; ignoring.\n";
                    break;
                }
            }

            uint32_t expected = computeChecksum(hdr.op, hdr.lsn, key, value);
            if (hdr.checksum != expected) {
                std::cerr << "[WAL WARNING] WAL checksum mismatch at tail (LSN=" << hdr.lsn
                          << "); ignoring torn write.\n";
                break;
            }

            if (hdr.lsn > maxLSNSeen) maxLSNSeen = hdr.lsn;

            WALOp op = static_cast<WALOp>(hdr.op);
            if (op == WALOp::CHECKPOINT) {
                if (onlyPending) entries.clear();
                continue;
            }
            entries.push_back({op, hdr.lsn, std::move(key), std::move(value)});
        }
        return entries;
    }

    // Legacy text WAL fallback (pre-Phase 4)
    file.close();
    std::ifstream textFile(walPath);
    std::string line;
    while (std::getline(textFile, line)) {
        if (line.empty()) continue;
        if (line == "CHECKPOINT") {
            if (onlyPending) entries.clear();
            continue;
        }
        if (line.rfind("INSERT|", 0) == 0) {
            std::string rest = line.substr(7);
            size_t delim = rest.find('|');
            if (delim == std::string::npos) continue;
            entries.push_back({WALOp::INSERT, 0, rest.substr(0, delim), rest.substr(delim + 1)});
        } else if (line.rfind("REMOVE|", 0) == 0) {
            entries.push_back({WALOp::REMOVE, 0, line.substr(7), ""});
        }
    }
    return entries;
}

std::vector<WALEntry> WALManager::readPending() {
    uint64_t maxSeen = 0;
    auto entries = parseFile(true, maxSeen);
    if (maxSeen >= nextLSN) nextLSN = maxSeen + 1;
    return entries;
}

std::vector<WALEntry> WALManager::readAll() {
    uint64_t maxSeen = 0;
    auto entries = parseFile(false, maxSeen);
    if (maxSeen >= nextLSN) nextLSN = maxSeen + 1;
    return entries;
}

void WALManager::sync() {
    syncFile();
}

void WALManager::clear() {
    if (walFile) {
        std::fclose(walFile);
        walFile = nullptr;
    }
    walFile = std::fopen(walPath.c_str(), "wb");
    if (walFile) {
        syncFile();
        std::fclose(walFile);
        walFile = nullptr;
    }
    openForAppend();
    std::cout << "[WAL] Log truncated after durable checkpoint.\n";
}

bool WALManager::hasPendingEntries() {
    return !readPending().empty();
}

void WALManager::ensureMinLSN(uint64_t minLSN) {
    if (minLSN > nextLSN) {
        nextLSN = minLSN;
    }
}
