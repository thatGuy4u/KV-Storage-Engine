# 🗄️ KVstorage

A mini key-value database engine built from scratch in C++17.

Inspired by systems like Redis and LevelDB — this project implements a fully
functional KV store with persistence, crash recovery, TTL, LRU eviction, and
a Redis-like CLI, all in ~1,000 lines of clean, well-commented C++.

## ✨ Features

| Feature | Description |
|---------|-------------|
| **In-memory hash map** | O(1) average-case GET/SET/DEL via `std::unordered_map` |
| **Binary WAL** | Write-Ahead Log with CRC32 checksums for crash recovery |
| **TTL support** | Keys can auto-expire after a configurable timeout |
| **LRU eviction** | Automatic eviction of least-recently-used keys when a limit is set |
| **Thread safety** | All operations protected by `std::mutex` |
| **WAL compaction** | Shrink the log file by removing overwritten/deleted entries |
| **Statistics** | Track hits, misses, evictions, expirations, and more |
| **Redis-like CLI** | Interactive REPL with familiar SET/GET/DEL commands |

## 🏗️ Architecture

```
                    ┌──────────────────────────────┐
                    │         User (CLI)           │
                    └──────────┬───────────────────┘
                               │ commands
                    ┌──────────▼───────────────────┐
                    │      REPL / Parser           │
                    │      (main.cpp)              │
                    └──────────┬───────────────────┘
                               │ method calls
                    ┌──────────▼───────────────────┐
                    │     KVStore Engine            │
                    │     (kv_store.h/.cpp)         │
                    │                              │
                    │  ┌─────────┐  ┌───────────┐  │
                    │  │ HashMap │  │ LRU List  │  │
                    │  │ O(1)    │◄─┤ std::list │  │
                    │  └────┬────┘  └───────────┘  │
                    │       │                      │
                    │  ┌────▼────────────────────┐  │
                    │  │ Binary WAL (CRC32)      │  │
                    │  │ Append-only log on disk  │  │
                    │  └─────────────────────────┘  │
                    └──────────────────────────────┘
```

### Binary WAL Record Format

Each record in the WAL file follows this binary layout:

```
┌────────┬────────┬─────────┬─────────┬───────────┬──────┬───────┬───────┐
│Marker  │OpType  │ KeyLen  │ ValLen  │ ExpireAt  │ Key  │ Value │ CRC32 │
│1 byte  │1 byte  │ 4 bytes │ 4 bytes │ 8 bytes   │ var  │ var   │4 bytes│
│ 0xAB   │ 1/2/3  │   LE    │   LE    │   LE      │      │       │  LE   │
└────────┴────────┴─────────┴─────────┴───────────┴──────┴───────┴───────┘
```

- **Marker (0xAB)**: Detects file corruption or misalignment
- **OpType**: 1=SET, 2=DEL, 3=CLEAR
- **CRC32**: IEEE 802.3 checksum over everything before it — partial/corrupt writes are detected and skipped during replay

## 📁 Project Structure

```
KVstorage/
├── CMakeLists.txt            # Build configuration
├── include/
│   └── kv_store.h            # KVStore class — full API
├── src/
│   ├── kv_store.cpp          # Engine implementation (~500 lines)
│   ├── main.cpp              # Interactive REPL (~270 lines)
│   └── benchmark.cpp         # Performance benchmarks
├── data/
│   ├── .gitignore            # Ignore WAL files
│   └── .gitkeep              # Keep directory in git
└── README.md
```

## 🚀 Quick Start

### Build (with g++)

```bash
# Compile the REPL
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/main.cpp -o kvstore.exe

# Compile the benchmark
g++ -std=c++17 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/benchmark.cpp -o kvbench.exe
```

### Build (with CMake)

```bash
cmake -S . -B build
cmake --build build
```

### Run

```bash
# Start the database
./kvstore.exe

# Run benchmarks
./kvbench.exe
```

## 💻 Commands

```
kvstore> SET name "Rahul Kumar"
OK

kvstore> GET name
"Rahul Kumar"

kvstore> SET session abc123 EX 60        # expires in 60 seconds
OK [TTL: 60000ms]

kvstore> TTL session
(integer) 59432 ms remaining

kvstore> SET temp data PX 5000           # expires in 5000 milliseconds
OK [TTL: 5000ms]

kvstore> DEL name
(integer) 1

kvstore> KEYS
1) "session"
2) "temp"

kvstore> STATS                           # engine statistics
  ┌─────────────────────────────────────┐
  │        Engine Statistics             │
  ├─────────────────────────────────────┤
  │  Keys:       2                      │
  │  SETs:       3                      │
  │  GETs:       1                      │
  │  Hit Rate:   100.0%                 │
  │  ...                                │
  └─────────────────────────────────────┘

kvstore> COMPACT                         # shrink WAL file
OK — WAL compacted: 312 B → 178 B (saved 134 B)

kvstore> EXIT
Bye!
```

## 📊 Benchmark

Run `./kvbench.exe` to see throughput on your machine. Example output:

```
  ⚡ KVstorage Benchmark — 100000 ops per test

  +------------------------+--------------+--------------+
  | Benchmark              | Time         | Throughput   |
  +------------------------+--------------+--------------+
  | SET (sequential)       |     xxx ms   |    xxxxx ops |
  | GET (100% hits)        |     xxx ms   |    xxxxx ops |
  | GET (100% misses)      |     xxx ms   |    xxxxx ops |
  | Mixed (80R / 20W)      |     xxx ms   |    xxxxx ops |
  | SET + TTL (10s)        |     xxx ms   |    xxxxx ops |
  | DEL (sequential)       |     xxx ms   |    xxxxx ops |
  +------------------------+--------------+--------------+
```

## 🧠 Key Concepts Learned

| Concept | Where It's Used |
|---------|----------------|
| Hash tables | `std::unordered_map` for O(1) key lookup |
| Linked lists | `std::list` for O(1) LRU eviction |
| Write-Ahead Logging | Binary WAL for crash recovery |
| CRC32 checksums | Data integrity verification |
| Binary serialization | Length-prefixed record format |
| Mutex locking | Thread-safe concurrent access |
| Lazy expiration | TTL checked on access, not on timer |
| Log compaction | Rewrite WAL with only live entries |

## 🗺️ Build Phases

- [x] **Phase 1** — In-memory KV store + REPL
- [x] **Phase 2** — Text-based WAL persistence
- [x] **Phase 3** — Binary WAL with CRC32 checksums
- [x] **Phase 4** — Thread safety, TTL, LRU eviction, statistics
- [x] **Phase 5** — Benchmarks, documentation, polish

## 📝 License

MIT — do whatever you want with it.

