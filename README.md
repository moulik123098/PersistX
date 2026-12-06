# PersistX

A hands-on educational storage engine built in modern **C++17**.

PersistX demonstrates how real-world databases (PostgreSQL, SQLite, RocksDB) manage persistent storage from scratch — covering **4 KB binary slotted pages**, **on-disk clustered B+ Trees**, **scan-resistant LRU-2 buffer management**, **counting Bloom filters**, **binary write-ahead logging (WAL)**, and **crash recovery**.

---

## Architecture

```text
Client (Debug TUI Menu / 13 Options)
        |
        v
  QueryEngine          <- Bloom-accelerated O(log_B n) B+ Tree queries
        |
        v
  PageManager          <- orchestrates writes, WAL logging, LSNs & recovery
      /       \
     v         v
 BPlusTree    WALManager
     |             |
     v             v
BufferPool    data/wal.log  (binary WAL1 · 32 B headers · FNV-1a CRC)
     |
     v
DiskManager   <- O(1) positioned 4,096 B page I/O + checksum verification
     |
     v
data/persistx.db       <- single binary paged file (4 KB/page)
```

Each layer has a single responsibility and a clean interface:

| Layer | Responsibility | Key Numbers / Details |
| :--- | :--- | :--- |
| **Record** | Basic variable-length key-value pair | `MAX_KEY_SIZE = 512 B`, `MAX_RECORD_BYTES = 4,048 B` |
| **Page** | Fixed 4 KB binary slotted page | `4,096 B` page, `40 B` header, `8 B` slot entries, 32-bit FNV-1a checksum |
| **DiskManager** | Single-file positioned page I/O | `O(1)` seek at `pageId * 4,096`, auto-migrates legacy `page_*.txt` |
| **BufferPool** | Pre-allocated frame cache (`std::deque`) | Default `10` frames (`40 KB`), **LRU-2** scan resistance, `PageGuard` pinning |
| **BloomFilter** | In-page 4-bit Counting Bloom Filter | `8,112` 4-bit counters (`4,056 B` payload), `7` hash probes (`FNV-1a + SplitMix64`) |
| **BPlusTree** | Clustered on-disk B+ Tree index | Sorted binary search per node, splits, sibling merge/borrow, free-page reuse |
| **WALManager** | Binary write-ahead log (`WAL1`) | `32 B` header + CRC, monotonic 64-bit `LSN`, `fsync` / `_commit`, truncates on flush |
| **PageManager** | Coordinates tree, WAL, LSNs & recovery | `O(1)` `recordCount` from Page `0`, idempotent WAL redo on startup |
| **QueryEngine** | High-level read/scan API | Exact `get`, sorted `listAll`, prefix filter, lexicographic range scan |

---

## Key Features & Numbers

- **Single Binary Paged File (`data/persistx.db`)** — All pages (`METADATA`, `BLOOM`, `BTREE_INTERNAL`, `BTREE_LEAF`, `FREE`) live in fixed **4,096-byte** slots inside one file (`0x50584442` magic, format `v3`). Cache misses perform a single $O(1)$ positioned read directly into a buffer frame instead of scanning the directory.
- **4 KB Binary Slotted Pages with Checksums** — Each page uses a **40-byte** `SlottedPageHeader` and **8-byte** `SlotEntry` directory growing forward while variable-length payloads grow backward from byte `4,096`. Supports **150+ small records per page**, in-place compaction, and a **32-bit FNV-1a** page checksum verified on every disk read.
- **On-Disk Clustered B+ Tree** — Replaces volatile `std::map` startup scans (`O(N)` rebuild eliminated; Page `0` metadata stores `rootPageId`, `nextPageId`, `freeListHeadPageId`, `bloomPageId`, `recordCount`, and `checkpointLSN` in `O(1)`).
  - **Internal nodes**: sorted `(key, 4 B childPageId)` routing entries + `leftmostChildPageId` (`O(log M)` binary search per node).
  - **Leaf nodes**: doubly-linked (`prevPageId` / `nextPageId`) sorted `(key, value)` pages for sequential prefix, range, and full scans.
  - **Dynamic rebalancing**: byte-balanced splits, sibling merges, key borrows/rotations, root collapse, and free-page list recycling.
- **Zero-Allocation Scan-Resistant Buffer Pool (LRU-2)** — Pre-allocates **10** fixed frames (`BUFFER_POOL_CAPACITY = 10`). Tracks `accessCount`, `lastAccess`, and `prevAccess` so single-hit sequential leaf scans (`k = 1`) are evicted before hot multi-hit internal/metadata pages (`k >= 2`), while `PageGuard` RAII pinning prevents active frames from eviction during splits/merges.
- **Persisted 4-Bit Counting Bloom Filter (`PageType::BLOOM`)** — **8,112** saturating counters (`0..15`) packed into **4,056 bytes** with **7** double-hashed probes. Rejects non-existent `get(key)` and `remove(key)` keys before touching B+ Tree pages, and uses `pageLSN` guards to stay idempotent across crash replays.
- **Binary WAL (`WAL1`) with Checksums, `fsync` & Truncation** — Logs **32-byte** binary headers (`0x57414C31`) with monotonic **64-bit LSNs** and **32-bit FNV-1a** record checksums.
  - Supports `WALSyncMode::ALWAYS` (durable `fsync` / `_commit` per op) and `WALSyncMode::ON_CHECKPOINT` (buffered bulk ingestion).
  - Ignores torn/corrupt tail writes after mid-write crashes, normalizes legacy text `wal.log` files automatically, and truncates `wal.log` to **0 bytes** after `flushAll()` / durable checkpoints.
- **Zero-Copy `std::string_view` & Cross-Platform Debug TUI** — Full-line input (`std::getline`, supporting spaces, `|`, and arbitrary strings), ANSI-colored terminal UI with a **6-entry** live event ring buffer, plus an updated interactive browser visualizer ([persistx_db.html](persistx_db.html)).

---

## Project Structure

```text
PersistentDatabase/
├── include/
│   ├── Record.h          # Key-value Record struct
│   ├── Page.h            # 4,096 B slotted page layout, headers & FNV-1a checksums
│   ├── DiskManager.h     # Single binary persistx.db I/O + legacy migration
│   ├── BufferPool.h      # 10-frame pre-allocated LRU-2 pool + RAII PageGuard
│   ├── BloomFilter.h     # 8,112-counter 4-bit Counting Bloom Filter (7 hashes)
│   ├── BPlusTree.h       # Clustered on-disk B+ Tree (splits, merges, leaf scans)
│   ├── WALManager.h      # Binary WAL1 with LSNs, CRC, fsync & truncation
│   ├── PageManager.h     # Storage coordinator + LSN-based crash recovery
│   └── QueryEngine.h     # Bloom-filtered point, prefix, range & full queries
├── src/
│   ├── main.cpp          # 13-option Debug TUI (full-line input, 6-event log)
│   ├── Page.cpp
│   ├── DiskManager.cpp
│   ├── BufferPool.cpp
│   ├── BPlusTree.cpp
│   ├── WALManager.cpp
│   ├── PageManager.cpp
│   └── QueryEngine.cpp
├── tests/
│   ├── test_disk_and_buffer.cpp  # Positioned I/O, checksums, LRU-2 & pinning
│   ├── test_slotted_page.cpp     # >64 records/page, tombstones, compaction, B+ ops
│   ├── test_bplus_tree.cpp       # 1,500-key splits, 1,400 deletes, Bloom & scans
│   └── test_wal_recovery.cpp     # Binary WAL1, torn tails, truncation & bulk sync
├── persistx_db.html      # Interactive v2.0 B+ Tree / Buffer / WAL simulator
├── CMakeLists.txt        # persistx_core library, db_engine & 4 CTest targets
└── .gitignore
```

---

## Building & Testing

**Prerequisites:** CMake `>= 3.16`, a C++17-compatible compiler (GCC, Clang, or MSVC).

```bash
# Configure
cmake -S . -B build

# Build (produces build/libpersistx_core.a, build/db_engine, and 4 test binaries)
cmake --build build

# Run the CTest suite (4/4 test targets)
ctest --test-dir build --output-on-failure
```

On Windows with MinGW:

```bash
cmake -S . -B build -G "MinGW Makefiles"
cmake --build build
ctest --test-dir build --output-on-failure
```

---

## Running

```bash
./build/db_engine
```

On startup, `PageManager` loads Page `0` metadata (`rootPageId`, `checkpointLSN`, `recordCount`, `bloomPageId`) in **$O(1)$**, migrates any legacy `page_*.txt` or text `wal.log` files if present, and replays any pending `WAL1` records with `lsn > checkpointLSN`.

### Menu Options (13 Actions)

```text
RECORDS
  1. Insert record        (full-line key & value, logs WAL1 + updates B+ Tree & Bloom)
  2. Remove record        (Bloom pre-check + B+ Tree delete with merge/borrow)
  3. Get by key           (Bloom pre-check + O(log_B n) B+ Tree point lookup)
  4. List all records     (sequential walk across linked leaf pages)

QUERIES
  5. Filter by prefix     (single descent + leaf-chain scan)
  6. Range query          (single descent to startKey + leaf scan to endKey)

INDEX
  7. Show index           (displays B+ Tree leaves and record counts)
  8. Rebuild index        (refreshes Counting Bloom Filter from leaf chain)

STORAGE
  9.  Display all pages   (prints B+ Tree hierarchy: internal & leaf pages)
  10. Buffer pool stats   (cached frames, dirty flags, k access counts, pins)
  11. Flush to disk       (flushes dirty pages, fsyncs persistx.db, truncates wal.log)

DANGER ZONE
  12. Crash               (abrupt std::exit(1) — skips flush & checkpoint)
  13. Exit                (safe flushAll() + WAL truncation + quit)
```

---

## How WAL Recovery Works

```text
Normal run:
  INSERT/REMOVE --> WALManager logs 32 B binary WAL1 record + fsync (assigns LSN)
                --> BPlusTree updates leaf/internal/bloom pages (stamps pageLSN)
                --> Modified frames marked dirty in 10-slot LRU-2 BufferPool
  FLUSH / EXIT  --> Page 0 checkpointLSN updated --> dirty frames flushed
                --> DiskManager::sync() fsyncs persistx.db --> wal.log truncated to 0 B

Crash run:
  INSERT/REMOVE --> durable in data/wal.log (with FNV-1a CRC)
  CRASH (12)    --> std::exit(1); dirty buffer frames & un-flushed splits lost

Next startup:
  PageManager reads Page 0 metadata (rootPageId, checkpointLSN)
  WALManager validates binary WAL1 records (ignores any torn/corrupt tail bytes)
  Entries with lsn > checkpointLSN replayed idempotently into B+ Tree & Bloom page
  Dirty pages flushed + fsynced --> wal.log truncated to 0 B --> engine ready
```

---

## Design Principles

1. **Fixed 4 KB Page Abstraction** — Every structure (`METADATA`, `BLOOM`, `BTREE_INTERNAL`, `BTREE_LEAF`, `FREE`) lives in uniform `4,096`-byte checksummed pages inside `data/persistx.db`.
2. **WAL Before Data** — Operations are logged and checksummed in `data/wal.log` with monotonic LSNs before mutating buffer frames.
3. **$O(1)$ Startup & Scan-Resistant Caching** — Persisted Page `0` metadata + on-disk B+ Tree eliminate startup table scans, while LRU-2 protects hot index nodes from leaf-scan eviction.
4. **Crash-First Idempotency** — Torn WAL tails are safely ignored, pageLSNs prevent Bloom counter skew on replay, and checkpoints atomically sync `persistx.db` before truncating the WAL.

---

## License

This project is for educational purposes.
