#pragma once

#include <chrono>
#include <cstdint>
#include <fstream>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// ═══════════════════════════════════════════════════════════════
//  WAL Binary Format Constants
// ═══════════════════════════════════════════════════════════════

/// Operation types stored in the binary WAL
enum class WalOp : uint8_t {
    SET   = 1,
    DEL   = 2,
    CLEAR = 3,
};

/// Magic marker byte at the start of each WAL record.
/// If we read a byte that isn't 0xAB, the file is corrupt or truncated.
constexpr uint8_t WAL_MARKER = 0xAB;

// ═══════════════════════════════════════════════════════════════
//  Configuration
// ═══════════════════════════════════════════════════════════════

/// Configuration for the KVStore engine.
struct KVConfig {
    std::string wal_path    = "data/kvstore.wal";  ///< WAL file location
    size_t      max_keys    = 0;                   ///< LRU eviction limit (0 = unlimited)
    bool        sync_writes = true;                ///< Flush WAL after each write
};

// ═══════════════════════════════════════════════════════════════
//  KVStore Engine
// ═══════════════════════════════════════════════════════════════

/**
 * KVStore — A mini key-value database engine.
 *
 * Features (Phase 1 → 5):
 *   ✅ In-memory hash map storage (O(1) average lookup)
 *   ✅ Binary WAL with CRC32 checksums for crash recovery
 *   ✅ Thread-safe operations via std::mutex
 *   ✅ TTL (time-to-live) with lazy expiration
 *   ✅ LRU eviction when max_keys is configured
 *   ✅ WAL compaction to reclaim disk space
 *   ✅ Performance statistics tracking
 *
 * Binary WAL Record Format (Phase 3):
 *   ┌────────┬────────┬─────────┬─────────┬───────────┬─────┬───────┬───────┐
 *   │Marker  │OpType  │ KeyLen  │ ValLen  │ ExpireAt  │ Key │ Value │ CRC32 │
 *   │1 byte  │1 byte  │ 4 bytes │ 4 bytes │ 8 bytes   │ var │ var   │4 bytes│
 *   │ 0xAB   │ 1/2/3  │   LE    │   LE    │   LE      │     │       │  LE   │
 *   └────────┴────────┴─────────┴─────────┴───────────┴─────┴───────┴───────┘
 *   CRC32 covers everything from Marker through Value.
 */
class KVStore {
public:
    explicit KVStore(const KVConfig& config = KVConfig{});
    ~KVStore();

    // Non-copyable (owns a file handle + mutex)
    KVStore(const KVStore&) = delete;
    KVStore& operator=(const KVStore&) = delete;

    // ─── Core Operations (all thread-safe) ─────────────────────

    /// Store a key-value pair.
    /// @param ttl_ms  Time-to-live in milliseconds (-1 = no expiry).
    /// @return true if this was a new key, false if it updated an existing one.
    bool set(const std::string& key, const std::string& value, int64_t ttl_ms = -1);

    /// Retrieve the value for a key.
    /// Returns std::nullopt if the key doesn't exist or has expired.
    /// Expired keys are lazily removed on access.
    std::optional<std::string> get(const std::string& key);

    /// Delete a key.
    /// @return true if the key existed and was removed.
    bool del(const std::string& key);

    // ─── Utility Operations (all thread-safe) ──────────────────

    /// Check if a key exists (also evicts if expired).
    bool exists(const std::string& key);

    /// Return all non-expired keys.
    std::vector<std::string> keys();

    /// Return key-value pairs matching a given prefix (e.g. "user:").
    /// If prefix is empty, returns all active key-value pairs up to `limit`.
    std::vector<std::pair<std::string, std::string>> scan(const std::string& prefix = "", size_t limit = 100);

    /// Return number of entries (may include not-yet-evicted expired keys).
    size_t count();

    /// Remove all entries.
    void clear();

    // ─── Atomic Transactions (MULTI / EXEC / DISCARD) ──────────

    struct TxOp {
        enum class Type { SET, DEL } type;
        std::string key;
        std::string value;
        int64_t ttl_ms = -1;
    };

    /// Atomically execute a batch of operations under a single mutex lock.
    /// Operations are committed to the WAL in a single atomic batch.
    /// Returns vector of result strings (e.g. "OK", ":1", ":0") for each op.
    std::vector<std::string> execTx(const std::vector<TxOp>& ops);

    // ─── TTL ───────────────────────────────────────────────────

    /// Get remaining TTL in milliseconds.
    ///   -1 = key exists but has no expiry
    ///   -2 = key does not exist (or has expired)
    int64_t ttl(const std::string& key);

    // ─── Persistence ───────────────────────────────────────────

    /// Compact the WAL — rewrite it with only live, non-expired entries.
    /// @return Number of bytes saved.
    int64_t compact();

    /// Current WAL file size in bytes.
    std::uintmax_t walSize() const;

    /// Number of WAL records replayed during startup.
    size_t replayedOps() const { return replayed_ops_; }

    // ─── Statistics ────────────────────────────────────────────

    struct Stats {
        size_t total_keys   = 0;
        size_t total_sets   = 0;
        size_t total_gets   = 0;
        size_t total_dels   = 0;
        size_t cache_hits   = 0;
        size_t cache_misses = 0;
        size_t evictions    = 0;
        size_t expirations  = 0;
        std::uintmax_t wal_size = 0;
    };

    /// Get current engine statistics.
    Stats stats();

private:
    // ─── Internal Entry ────────────────────────────────────────

    struct Entry {
        std::string value;
        int64_t expire_at;  ///< -1 = no expiry, else absolute ms since Unix epoch
        std::list<std::string>::iterator lru_it;  ///< Position in the LRU list
    };

    // ─── Helpers ───────────────────────────────────────────────

    /// Current time in ms since Unix epoch (system_clock for persistence).
    static int64_t now_ms();

    /// Check if an entry's TTL has passed.
    bool isExpired(const Entry& e) const;

    /// Move a key to the front (most-recently-used) of the LRU list.
    void touchLRU(const std::string& key, Entry& entry);

    /// If max_keys is set and exceeded, evict least-recently-used entries.
    void evictIfNeeded();

    // ─── WAL Binary I/O ────────────────────────────────────────

    void replayLog();
    void walWriteSet(const std::string& key, const std::string& value, int64_t expire_at);
    void walWriteDel(const std::string& key);
    void walWriteClear();

    // ─── State ─────────────────────────────────────────────────

    KVConfig config_;
    mutable std::ofstream wal_file_;  // mutable: walSize() flushes in a const context
    size_t replayed_ops_ = 0;

    mutable std::mutex mutex_;
    std::unordered_map<std::string, Entry> store_;
    std::list<std::string> lru_list_;  ///< Front = most recently used

    // Counters
    size_t stat_sets_ = 0, stat_gets_ = 0, stat_dels_ = 0;
    size_t stat_hits_ = 0, stat_misses_ = 0;
    size_t stat_evictions_ = 0, stat_expired_ = 0;
};
