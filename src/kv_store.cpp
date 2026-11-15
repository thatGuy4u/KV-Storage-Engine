#include "kv_store.h"

#include <cstring>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <vector>

using namespace std;
namespace fs = filesystem;

// ═══════════════════════════════════════════════════════════════
//  CRC32 (IEEE 802.3 polynomial — same as zlib, PNG, etc.)
// ═══════════════════════════════════════════════════════════════
//
//  Why CRC32?  Every record in our binary WAL ends with a 4-byte
//  checksum so we can detect partial/corrupt writes.  If the CRC
//  doesn't match during replay, we stop — the record was not
//  fully flushed before a crash.
//
//  The table is generated once from the polynomial 0xEDB88320
//  (bit-reversed form of the standard CRC-32 polynomial).

static uint32_t crc32_table[256];
static bool     crc32_ready = false;

static void crc32_init() {
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int j = 0; j < 8; ++j)
            c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : c >> 1;
        crc32_table[i] = c;
    }
    crc32_ready = true;
}

static uint32_t crc32(const void* data, size_t len) {
    if (!crc32_ready) crc32_init();
    auto* p = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i)
        crc = (crc >> 8) ^ crc32_table[(crc ^ p[i]) & 0xFF];
    return crc ^ 0xFFFFFFFFu;
}

// ═══════════════════════════════════════════════════════════════
//  Binary I/O Helpers
// ═══════════════════════════════════════════════════════════════
//
//  We store integers in the host's native byte order (little-endian
//  on x86/x64).  A production database would use explicit LE
//  encoding for portability, but for a learning project on Windows
//  this is fine and much simpler.

/// Append a value's raw bytes to a buffer.
template<typename T>
static void buf_put(vector<char>& buf, T val) {
    auto* p = reinterpret_cast<const char*>(&val);
    buf.insert(buf.end(), p, p + sizeof(T));
}

/// Read a value's raw bytes from an input stream.
template<typename T>
static bool stream_get(ifstream& in, T& val) {
    return static_cast<bool>(in.read(reinterpret_cast<char*>(&val), sizeof(T)));
}

// ═══════════════════════════════════════════════════════════════
//  Time Helpers
// ═══════════════════════════════════════════════════════════════

int64_t KVStore::now_ms() {
    // system_clock gives wall-clock time → survives program restarts
    return chrono::duration_cast<chrono::milliseconds>(
        chrono::system_clock::now().time_since_epoch()
    ).count();
}

bool KVStore::isExpired(const Entry& e) const {
    return e.expire_at >= 0 && now_ms() > e.expire_at;
}

// ═══════════════════════════════════════════════════════════════
//  LRU Helpers
// ═══════════════════════════════════════════════════════════════
//
//  The LRU list is a std::list<string> where the FRONT is the
//  most-recently-used key.  Each Entry stores an iterator into
//  this list so we can splice/erase in O(1).
//
//  When max_keys > 0 and the store exceeds that limit, we evict
//  from the BACK (least-recently-used).

void KVStore::touchLRU(const string& key, Entry& entry) {
    // Move to front (most-recently-used)
    lru_list_.erase(entry.lru_it);
    lru_list_.push_front(key);
    entry.lru_it = lru_list_.begin();
}

void KVStore::evictIfNeeded() {
    while (config_.max_keys > 0 && store_.size() > config_.max_keys) {
        const string& victim = lru_list_.back();
        // Log the eviction so replay is consistent
        walWriteDel(victim);
        store_.erase(victim);
        lru_list_.pop_back();
        ++stat_evictions_;
    }
}

// ═══════════════════════════════════════════════════════════════
//  Constructor / Destructor
// ═══════════════════════════════════════════════════════════════

KVStore::KVStore(const KVConfig& config) : config_(config) {
    // Ensure the WAL directory exists
    fs::path parent = fs::path(config_.wal_path).parent_path();
    if (!parent.empty() && !fs::exists(parent))
        fs::create_directories(parent);

    // Replay existing WAL to rebuild in-memory state
    replayLog();

    // Open WAL in binary append mode for future writes
    wal_file_.open(config_.wal_path, ios::binary | ios::app);
    if (!wal_file_.is_open())
        throw runtime_error("Cannot open WAL file: " + config_.wal_path);
}

KVStore::~KVStore() {
    if (wal_file_.is_open()) {
        wal_file_.flush();
        wal_file_.close();
    }
}

// ═══════════════════════════════════════════════════════════════
//  Core Operations
// ═══════════════════════════════════════════════════════════════

bool KVStore::set(const string& key, const string& value, int64_t ttl_ms) {
    lock_guard<mutex> lock(mutex_);
    ++stat_sets_;

    int64_t expire_at = (ttl_ms > 0) ? now_ms() + ttl_ms : -1;

    // Write-Ahead: persist to WAL BEFORE modifying memory.
    // This ensures that if we crash after the write but before
    // updating memory, the operation is still recoverable.
    walWriteSet(key, value, expire_at);

    auto it = store_.find(key);
    if (it != store_.end()) {
        // Update existing key — refresh LRU position
        touchLRU(key, it->second);
        it->second.value     = value;
        it->second.expire_at = expire_at;
        // No evictIfNeeded() here — updating an existing key
        // doesn't change store size, so eviction isn't needed.
        return false;  // not new
    }

    // Insert new key at LRU front
    lru_list_.push_front(key);
    store_[key] = Entry{value, expire_at, lru_list_.begin()};
    evictIfNeeded();
    return true;  // new key
}

optional<string> KVStore::get(const string& key) {
    lock_guard<mutex> lock(mutex_);
    ++stat_gets_;

    auto it = store_.find(key);
    if (it == store_.end()) {
        ++stat_misses_;
        return nullopt;
    }

    // Lazy expiration: if TTL has passed, delete the entry now
    if (isExpired(it->second)) {
        walWriteDel(key);
        lru_list_.erase(it->second.lru_it);
        store_.erase(it);
        ++stat_expired_;
        ++stat_misses_;
        return nullopt;
    }

    ++stat_hits_;
    touchLRU(key, it->second);
    return it->second.value;
}

bool KVStore::del(const string& key) {
    lock_guard<mutex> lock(mutex_);
    ++stat_dels_;

    auto it = store_.find(key);
    if (it == store_.end()) return false;

    walWriteDel(key);
    lru_list_.erase(it->second.lru_it);
    store_.erase(it);
    return true;
}

// ═══════════════════════════════════════════════════════════════
//  Utility Operations
// ═══════════════════════════════════════════════════════════════

bool KVStore::exists(const string& key) {
    lock_guard<mutex> lock(mutex_);
    auto it = store_.find(key);
    if (it == store_.end()) return false;

    if (isExpired(it->second)) {
        walWriteDel(key);
        lru_list_.erase(it->second.lru_it);
        store_.erase(it);
        ++stat_expired_;
        return false;
    }
    return true;
}

vector<string> KVStore::keys() {
    lock_guard<mutex> lock(mutex_);
    vector<string> result;

    // Collect non-expired keys, lazily evict expired ones
    for (auto it = store_.begin(); it != store_.end(); ) {
        if (isExpired(it->second)) {
            walWriteDel(it->first);  // log expiry to WAL for consistency
            lru_list_.erase(it->second.lru_it);
            it = store_.erase(it);
            ++stat_expired_;
        } else {
            result.push_back(it->first);
            ++it;
        }
    }
    return result;
}

vector<pair<string, string>> KVStore::scan(const string& prefix, size_t limit) {
    lock_guard<mutex> lock(mutex_);
    vector<pair<string, string>> result;

    for (auto it = store_.begin(); it != store_.end() && result.size() < limit; ) {
        if (isExpired(it->second)) {
            walWriteDel(it->first);
            lru_list_.erase(it->second.lru_it);
            it = store_.erase(it);
            ++stat_expired_;
        } else {
            // C++20/C++23 native starts_with
            if (prefix.empty() || it->first.starts_with(prefix)) {
                result.emplace_back(it->first, it->second.value);
            }
            ++it;
        }
    }
    return result;
}

size_t KVStore::count() {
    lock_guard<mutex> lock(mutex_);
    return store_.size();
}

void KVStore::clear() {
    lock_guard<mutex> lock(mutex_);
    if (!store_.empty()) {
        walWriteClear();
        store_.clear();
        lru_list_.clear();
    }
}

// ═══════════════════════════════════════════════════════════════
//  Atomic Transactions
// ═══════════════════════════════════════════════════════════════

vector<string> KVStore::execTx(const vector<TxOp>& ops) {
    lock_guard<mutex> lock(mutex_);
    vector<string> results;
    results.reserve(ops.size());

    for (const auto& op : ops) {
        if (op.type == TxOp::Type::SET) {
            ++stat_sets_;
            int64_t expire_at = (op.ttl_ms > 0) ? now_ms() + op.ttl_ms : -1;
            walWriteSet(op.key, op.value, expire_at);

            auto it = store_.find(op.key);
            if (it != store_.end()) {
                touchLRU(op.key, it->second);
                it->second.value = op.value;
                it->second.expire_at = expire_at;
                results.push_back("OK");
            } else {
                lru_list_.push_front(op.key);
                store_[op.key] = Entry{op.value, expire_at, lru_list_.begin()};
                evictIfNeeded();
                results.push_back("OK");
            }
        } else if (op.type == TxOp::Type::DEL) {
            ++stat_dels_;
            auto it = store_.find(op.key);
            if (it != store_.end()) {
                walWriteDel(op.key);
                lru_list_.erase(it->second.lru_it);
                store_.erase(it);
                results.push_back(":1");
            } else {
                results.push_back(":0");
            }
        }
    }
    return results;
}

// ═══════════════════════════════════════════════════════════════
//  TTL
// ═══════════════════════════════════════════════════════════════

int64_t KVStore::ttl(const string& key) {
    lock_guard<mutex> lock(mutex_);
    auto it = store_.find(key);
    if (it == store_.end()) return -2;

    if (it->second.expire_at < 0) return -1;  // no expiry set

    int64_t remaining = it->second.expire_at - now_ms();
    if (remaining <= 0) {
        // Already expired — clean up
        walWriteDel(key);
        lru_list_.erase(it->second.lru_it);
        store_.erase(it);
        ++stat_expired_;
        return -2;
    }
    return remaining;
}

// ═══════════════════════════════════════════════════════════════
//  WAL Binary Write
// ═══════════════════════════════════════════════════════════════
//
//  Each write builds the full record in a vector<char> buffer,
//  computes CRC32 over the payload, appends the CRC, then writes
//  the entire buffer to the WAL file in one shot.
//
//  Record layout:
//    [marker 1B][op 1B][key_len 4B][val_len 4B][expire_at 8B]
//    [key N bytes][value M bytes]
//    [crc32 4B]
//  Total overhead per record: 22 bytes (header + CRC)

void KVStore::walWriteSet(const string& key, const string& value, int64_t expire_at) {
    vector<char> buf;
    buf.reserve(22 + key.size() + value.size());

    buf_put(buf, WAL_MARKER);
    buf_put(buf, static_cast<uint8_t>(WalOp::SET));
    buf_put(buf, static_cast<uint32_t>(key.size()));
    buf_put(buf, static_cast<uint32_t>(value.size()));
    buf_put(buf, expire_at);
    buf.insert(buf.end(), key.begin(), key.end());
    buf.insert(buf.end(), value.begin(), value.end());

    uint32_t checksum = crc32(buf.data(), buf.size());
    buf_put(buf, checksum);

    wal_file_.write(buf.data(), static_cast<streamsize>(buf.size()));
    if (config_.sync_writes) wal_file_.flush();
    // TODO: check wal_file_.good() — a disk-full write fails silently here
}

void KVStore::walWriteDel(const string& key) {
    vector<char> buf;
    buf.reserve(22 + key.size());

    buf_put(buf, WAL_MARKER);
    buf_put(buf, static_cast<uint8_t>(WalOp::DEL));
    buf_put(buf, static_cast<uint32_t>(key.size()));
    buf_put(buf, static_cast<uint32_t>(0));           // no value
    buf_put(buf, static_cast<int64_t>(0));             // no expiry
    buf.insert(buf.end(), key.begin(), key.end());

    uint32_t checksum = crc32(buf.data(), buf.size());
    buf_put(buf, checksum);

    wal_file_.write(buf.data(), static_cast<streamsize>(buf.size()));
    if (config_.sync_writes) wal_file_.flush();
}

void KVStore::walWriteClear() {
    vector<char> buf;
    buf.reserve(22);

    buf_put(buf, WAL_MARKER);
    buf_put(buf, static_cast<uint8_t>(WalOp::CLEAR));
    buf_put(buf, static_cast<uint32_t>(0));
    buf_put(buf, static_cast<uint32_t>(0));
    buf_put(buf, static_cast<int64_t>(0));

    uint32_t checksum = crc32(buf.data(), buf.size());
    buf_put(buf, checksum);

    wal_file_.write(buf.data(), static_cast<streamsize>(buf.size()));
    if (config_.sync_writes) wal_file_.flush();
}

// ═══════════════════════════════════════════════════════════════
//  WAL Binary Read (Replay on Startup)
// ═══════════════════════════════════════════════════════════════
//
//  On construction, we open the WAL file and replay every valid
//  record to rebuild the in-memory hash map + LRU list.
//
//  If we hit a bad marker or CRC mismatch, we stop — that record
//  (and everything after it) was a partial write from a crash.
//  The data before it is guaranteed consistent.

void KVStore::replayLog() {
    ifstream in(config_.wal_path, ios::binary);
    if (!in.is_open()) return;  // no WAL yet — fresh start

    replayed_ops_ = 0;

    while (in.peek() != EOF) {
        // ── Read fixed header (18 bytes) ──
        uint8_t  marker, op;
        uint32_t key_len, val_len;
        int64_t  expire_at;

        if (!stream_get(in, marker))    break;
        if (marker != WAL_MARKER)       break;  // corruption
        if (!stream_get(in, op))        break;
        if (!stream_get(in, key_len))   break;
        if (!stream_get(in, val_len))   break;
        if (!stream_get(in, expire_at)) break;

        // ── Read variable-length key + value ──
        string key(key_len, '\0');
        if (key_len > 0 && !in.read(key.data(), key_len)) break;

        string value(val_len, '\0');
        if (val_len > 0 && !in.read(value.data(), val_len)) break;

        // ── Read and verify CRC32 ──
        uint32_t stored_crc;
        if (!stream_get(in, stored_crc)) break;

        // Rebuild the record payload to verify CRC
        vector<char> buf;
        buf_put(buf, marker);
        buf_put(buf, op);
        buf_put(buf, key_len);
        buf_put(buf, val_len);
        buf_put(buf, expire_at);
        buf.insert(buf.end(), key.begin(), key.end());
        buf.insert(buf.end(), value.begin(), value.end());

        if (crc32(buf.data(), buf.size()) != stored_crc) break;  // corrupt

        // ── Apply the operation ──
        auto wal_op = static_cast<WalOp>(op);

        if (wal_op == WalOp::SET) {
            auto it = store_.find(key);
            if (it != store_.end()) {
                // Key already exists from earlier record — update
                lru_list_.erase(it->second.lru_it);
            }
            lru_list_.push_front(key);
            store_[key] = Entry{value, expire_at, lru_list_.begin()};

        } else if (wal_op == WalOp::DEL) {
            auto it = store_.find(key);
            if (it != store_.end()) {
                lru_list_.erase(it->second.lru_it);
                store_.erase(it);
            }

        } else if (wal_op == WalOp::CLEAR) {
            store_.clear();
            lru_list_.clear();
        }
        // Unknown ops are skipped (forward compatibility)

        ++replayed_ops_;
    }

    // Clean up entries whose TTL expired while the program was stopped
    for (auto it = store_.begin(); it != store_.end(); ) {
        if (isExpired(it->second)) {
            lru_list_.erase(it->second.lru_it);
            it = store_.erase(it);
        } else {
            ++it;
        }
    }
}

// ═══════════════════════════════════════════════════════════════
//  Compaction
// ═══════════════════════════════════════════════════════════════
//
//  Over time the WAL grows with every SET/DEL. Compaction writes
//  a new WAL containing only the current live (non-expired) entries,
//  then atomically replaces the old file.
//
//  Example: 1000 SETs + 999 DELs → WAL has 1999 records.
//  After compaction → WAL has 1 record. Huge space savings.

int64_t KVStore::compact() {
    lock_guard<mutex> lock(mutex_);

    // Flush and close current WAL so OS updates directory entry file size
    if (wal_file_.is_open()) {
        wal_file_.flush();
        wal_file_.close();
    }

    auto old_size = static_cast<int64_t>(walSize());

    // Write only live state to a temp file
    string temp_path = config_.wal_path + ".tmp";
    {
        ofstream temp(temp_path, ios::binary | ios::trunc);
        if (!temp.is_open()) {
            // Reopen WAL before throwing so object remains valid
            wal_file_.open(config_.wal_path, ios::binary | ios::app);
            throw runtime_error("Cannot create temp file for compaction");
        }

        for (const auto& [key, entry] : store_) {
            if (isExpired(entry)) continue;  // skip expired

            vector<char> buf;
            buf_put(buf, WAL_MARKER);
            buf_put(buf, static_cast<uint8_t>(WalOp::SET));
            buf_put(buf, static_cast<uint32_t>(key.size()));
            buf_put(buf, static_cast<uint32_t>(entry.value.size()));
            buf_put(buf, entry.expire_at);
            buf.insert(buf.end(), key.begin(), key.end());
            buf.insert(buf.end(), entry.value.begin(), entry.value.end());

            uint32_t checksum = crc32(buf.data(), buf.size());
            buf_put(buf, checksum);

            temp.write(buf.data(), static_cast<streamsize>(buf.size()));
        }
        temp.flush();
    }

    // Atomic replace: remove old WAL if needed, rename temp -> wal
    error_code ec;
    fs::remove(config_.wal_path, ec); // ensure destination is clear for rename
    fs::rename(temp_path, config_.wal_path);

    wal_file_.open(config_.wal_path, ios::binary | ios::app);
    if (!wal_file_.is_open())
        throw runtime_error("Cannot reopen WAL after compaction: " + config_.wal_path);

    auto new_size = static_cast<int64_t>(walSize());
    return old_size - new_size;
}

uintmax_t KVStore::walSize() const {
    // If open and has an active write position, tellp() gives exact bytes
    if (wal_file_.is_open()) {
        wal_file_.flush();
        auto pos = wal_file_.tellp();
        if (pos > 0) return static_cast<uintmax_t>(pos);
    }
    error_code ec;
    auto sz = fs::file_size(config_.wal_path, ec);
    return ec ? 0 : sz;
}

// ═══════════════════════════════════════════════════════════════
//  Statistics
// ═══════════════════════════════════════════════════════════════

KVStore::Stats KVStore::stats() {
    lock_guard<mutex> lock(mutex_);
    return Stats{
        store_.size(),
        stat_sets_, stat_gets_, stat_dels_,
        stat_hits_, stat_misses_,
        stat_evictions_, stat_expired_,
        walSize()
    };
}
