#ifndef BLOOMFILTER_H
#define BLOOMFILTER_H

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "Page.h"

class CountingBloomFilter {
public:
    static constexpr size_t PAYLOAD_OFFSET = sizeof(SlottedPageHeader);
    static constexpr size_t NUM_BYTES = PAGE_SIZE - PAYLOAD_OFFSET;
    static constexpr size_t NUM_COUNTERS = NUM_BYTES * 2;
    static constexpr uint8_t HASH_COUNT = 7;

private:
    static uint64_t fnv1a64(std::string_view key) {
        uint64_t h = 14695981039346656037ULL;
        for (unsigned char c : key) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        return h;
    }

    static uint64_t splitmix64(uint64_t x) {
        x += 0x9e3779b97f4a7c15ULL;
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    static uint8_t getNibble(const uint8_t* buf, size_t idx) {
        uint8_t byte = buf[idx >> 1];
        return (idx & 1u) ? static_cast<uint8_t>((byte >> 4) & 0x0Fu)
                          : static_cast<uint8_t>(byte & 0x0Fu);
    }

    static void setNibble(uint8_t* buf, size_t idx, uint8_t val) {
        uint8_t& byte = buf[idx >> 1];
        if (idx & 1u) {
            byte = static_cast<uint8_t>((byte & 0x0Fu) | ((val & 0x0Fu) << 4));
        } else {
            byte = static_cast<uint8_t>((byte & 0xF0u) | (val & 0x0Fu));
        }
    }

public:
    static void add(std::string_view key, uint8_t* rawPageBytes) {
        uint8_t* payload = rawPageBytes + PAYLOAD_OFFSET;
        const uint64_t h1 = fnv1a64(key);
        const uint64_t h2 = splitmix64(h1) | 1ULL;

        for (uint8_t i = 0; i < HASH_COUNT; ++i) {
            size_t idx = static_cast<size_t>((h1 + i * h2) % NUM_COUNTERS);
            uint8_t c = getNibble(payload, idx);
            if (c < 15) {
                setNibble(payload, idx, static_cast<uint8_t>(c + 1));
            }
        }
    }

    static void remove(std::string_view key, uint8_t* rawPageBytes) {
        uint8_t* payload = rawPageBytes + PAYLOAD_OFFSET;
        const uint64_t h1 = fnv1a64(key);
        const uint64_t h2 = splitmix64(h1) | 1ULL;

        for (uint8_t i = 0; i < HASH_COUNT; ++i) {
            size_t idx = static_cast<size_t>((h1 + i * h2) % NUM_COUNTERS);
            uint8_t c = getNibble(payload, idx);
            if (c > 0 && c < 15) {
                setNibble(payload, idx, static_cast<uint8_t>(c - 1));
            }
        }
    }

    static bool mayContain(std::string_view key, const uint8_t* rawPageBytes) {
        const uint8_t* payload = rawPageBytes + PAYLOAD_OFFSET;
        const uint64_t h1 = fnv1a64(key);
        const uint64_t h2 = splitmix64(h1) | 1ULL;

        for (uint8_t i = 0; i < HASH_COUNT; ++i) {
            size_t idx = static_cast<size_t>((h1 + i * h2) % NUM_COUNTERS);
            if (getNibble(payload, idx) == 0) {
                return false;
            }
        }
        return true;
    }
};

#endif
