# 🗄️ KVstorage — Mini Key-Value Database & Redis-compatible Server

A high-performance key-value database engine and network server built from scratch in C++23.

Inspired by systems like Redis and LevelDB — this project implements a fully
functional KV store with persistence, crash recovery, TTL, LRU eviction, a Redis-compatible
TCP server, and interactive CLI, clocking over **1.5 Million writes/sec** and **6.7 Million reads/sec**.

## ✨ Features

| Feature | Description |
|---------|-------------|
| **In-memory hash map** | O(1) average-case GET/SET/DEL via `std::unordered_map` |
| **Binary WAL** | Write-Ahead Log with CRC32 checksums for crash recovery |
| **TTL support** | Keys can auto-expire after a configurable timeout (`EX` / `PX`) |
| **LRU eviction** | Automatic eviction of least-recently-used keys when capacity limit is set |
| **Thread safety** | Full multithreaded concurrent read/write protection via `std::mutex` |
| **WAL compaction** | Shrink log files by rewriting only live non-expired keys (50% reduction) |
| **Statistics** | Track cumulative hits, misses, evictions, expirations, and throughput |
| **Interactive CLI** | Redis-like REPL with clean ASCII borders and command parser |
| **TCP Network Server** | Standalone multi-client server (`kvserver.exe`) on port 6380 (RESP protocol) |
| **Automated Test Suite** | 7 comprehensive unit test suites covering edge cases and corruption |

## 🏗️ Architecture

```
                    +--------------------------------+
                    |  Clients (CLI / TCP / Python)  |
                    +---------------+----------------+
                                    | commands
                    +---------------v----------------+
                    |    Parser / Command Dispatch   |
                    +---------------+----------------+
                                    | thread-safe calls
                    +---------------v----------------+
                    |         KVStore Engine         |
                    |                                |
                    |  +---------+   +------------+  |
                    |  | HashMap |   |  LRU List  |  |
                    |  |  O(1)   |<--|  std::list |  |
                    |  +----+----+   +------------+  |
                    |       |                        |
                    |  +----v---------------------+  |
                    |  | Binary WAL (CRC32)       |  |
                    |  | Append-only disk log     |  |
                    |  +--------------------------+  |
                    +--------------------------------+
```

### Binary WAL Record Format

```
+--------+--------+---------+---------+-----------+------+-------+-------+
| Marker | OpType | KeyLen  | ValLen  | ExpireAt  | Key  | Value | CRC32 |
| 1 byte | 1 byte | 4 bytes | 4 bytes | 8 bytes   | var  | var   |4 bytes|
|  0xAB  | 1/2/3  |   LE    |   LE    |   LE      |      |       |  LE   |
+--------+--------+---------+---------+-----------+------+-------+-------+
```

* **Marker (`0xAB`)**: Detects file corruption or alignment loss.
* **OpType**: `1` = SET, `2` = DEL, `3` = CLEAR.
* **CRC32**: IEEE 802.3 checksum over header and payload — corrupted or partial writes from a sudden crash are automatically detected and rejected during replay.

## 📁 Project Structure

```
KVstorage/
├── build.bat                 # 1-Click build script for Windows
├── CMakeLists.txt            # CMake build configuration
├── client.py                 # Python network test client
├── include/
│   └── kv_store.h            # Engine public API & types
├── src/
│   ├── kv_store.cpp          # Engine core (WAL, CRC32, LRU, TTL, compaction)
│   ├── main.cpp              # Interactive CLI REPL
│   ├── server.cpp            # Multithreaded TCP Server (port 6380)
│   └── benchmark.cpp         # 100K ops performance benchmark
├── tests/
│   └── test_kvstore.cpp      # Automated unit test suite (7 suites)
├── data/
│   ├── .gitignore            # Ignore runtime WAL files
│   └── .gitkeep              # Directory placeholder
└── README.md
```

## 🚀 Quick Start

### 1-Click Build (Windows)
```cmd
.\build.bat
```
*Builds `kvstore.exe`, `kvserver.exe`, `kvbench.exe`, and `kvtest.exe` automatically.*

### Manual Build (MinGW g++)
```bash
# Core CLI REPL
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/main.cpp -o kvstore.exe

# TCP Network Server
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/server.cpp -lws2_32 -o kvserver.exe

# Benchmark
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/benchmark.cpp -o kvbench.exe

# Automated Tests
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp tests/test_kvstore.cpp -o kvtest.exe
```

---

## 💻 Running the Applications

### 1. Interactive CLI Database (`kvstore.exe`)
```powershell
.\kvstore.exe
```
```text
kvstore> SET name "Rahul Kumar"
OK
kvstore> SET token secret123 EX 10
OK [TTL: 10000ms]
kvstore> GET name
"Rahul Kumar"
kvstore> TTL token
(integer) 8420 ms remaining
kvstore> STATS
kvstore> EXIT
```

### 2. Standalone TCP Server (`kvserver.exe`)
Run in one terminal:
```powershell
.\kvserver.exe
```
Output:
```text
  +-------------------------------------------------------------+
  |     [KVstorage TCP Server] Mini-Redis Database Engine       |
  +-------------------------------------------------------------+
  [*] Ready! Listening on 127.0.0.1:6380
  [*] Protocol: RESP / Redis compatible (SET, GET, DEL, PING...)
  [*] Thread-safe multithreaded client concurrency active
```
In another terminal, connect using Python or telnet/netcat:
```powershell
python client.py
```

### 3. Automated Unit Tests (`kvtest.exe`)
```powershell
.\kvtest.exe
```
Output:
```text
  [TEST] Running KVstorage Automated Test Suite
  =============================================
  [PASS] test_basic_crud
  [PASS] test_wal_persistence
  [PASS] test_crc32_corruption_handling
  [PASS] test_ttl_expiry
  [PASS] test_lru_eviction
  [PASS] test_wal_compaction
  [PASS] test_concurrency

  [SUCCESS] ALL 7 TEST SUITES PASSED! (0 failures)
```

### 4. Performance Benchmarks (`kvbench.exe`)
```powershell
.\kvbench.exe
```
```text
  +----------------------+-------------+--------------------------+
  | Benchmark Target     | Time Taken  | Throughput (Speed)       |
  +----------------------+-------------+--------------------------+
  | SET (sequential)     |     65.4 ms |  1,528,816 ( 1.53 M/s)   |
  | GET (100% hits)      |     14.8 ms |  6,758,903 ( 6.76 M/s)   |
  | GET (100% misses)    |      8.6 ms | 11,562,565 (11.56 M/s)   |
  | Mixed (80R / 20W)    |     60.7 ms |  1,647,151 ( 1.65 M/s)   |
  | SET + TTL (10s)      |     71.6 ms |  1,396,533 ( 1.40 M/s)   |
  | DEL (sequential)     |     44.4 ms |  2,254,009 ( 2.25 M/s)   |
  +----------------------+-------------+--------------------------+
```

## 🧠 Key Computer Science Concepts Learned

1. **Hash Tables & Amortized O(1):** Using `std::unordered_map` for instant key lookups.
2. **Write-Ahead Logging (WAL):** Ensuring ACID durability by logging operations prior to RAM mutation.
3. **CRC32 Checksums:** IEEE 802.3 bit math to guarantee disk record integrity.
4. **LRU Eviction with O(1) Splicing:** Combining a hash map with a doubly-linked list (`std::list`).
5. **Lazy Expiration (TTL):** Evicting expired keys on access without costly timer loops.
6. **Concurrency & Thread Safety:** Resource synchronization using `std::mutex` and RAII guards (`std::lock_guard`).
7. **Network Programming:** Multithreaded TCP socket server handling multiple remote clients simultaneously.

## 📝 License

MIT License — free to use and modify for learning, projects, and interviews.
