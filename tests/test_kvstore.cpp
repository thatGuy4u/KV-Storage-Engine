#include "kv_store.h"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace std;
namespace fs = filesystem;

// Helper: colored test output
static void log_pass(const string& test_name) {
    cout << "  [PASS] " << test_name << "\n";
}

// ─────────────────────────────────────────────────────────────
// 1. Basic CRUD Operations
// ─────────────────────────────────────────────────────────────
void test_basic_crud() {
    string wal = "data/test_crud.wal";
    fs::remove(wal);

    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        // SET & GET
        assert(db.set("user", "Aman") == true);       // new key
        assert(db.set("user", "Rahul") == false);     // update
        assert(db.get("user").value() == "Rahul");

        // Empty string value support
        assert(db.set("empty", "") == true);
        assert(db.get("empty").has_value() && db.get("empty").value() == "");

        // EXISTS
        assert(db.exists("user") == true);
        assert(db.exists("nonexistent") == false);

        // COUNT & KEYS
        assert(db.count() == 2);
        auto keys = db.keys();
        assert(keys.size() == 2);

        // DEL
        assert(db.del("user") == true);
        assert(db.del("user") == false);
        assert(db.get("user") == nullopt);
        assert(db.count() == 1);

        // SCAN (prefix search)
        db.set("user:1", "Alice");
        db.set("user:2", "Bob");
        db.set("order:1", "Pizza");
        auto user_matches = db.scan("user:");
        assert(user_matches.size() == 2);
        auto order_matches = db.scan("order:");
        assert(order_matches.size() == 1);
        assert(order_matches[0].second == "Pizza");

        // CLEAR
        db.clear();
        assert(db.count() == 0);
    }

    fs::remove(wal);
    log_pass("test_basic_crud");
}

// ─────────────────────────────────────────────────────────────
// 2. Binary WAL Persistence & Crash Recovery
// ─────────────────────────────────────────────────────────────
void test_wal_persistence() {
    string wal = "data/test_persist.wal";
    fs::remove(wal);

    // Session 1: Write data and exit
    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        db.set("k1", "v1");
        db.set("k2", "v2");
        db.set("k3", "v3");
        db.del("k2");
    }

    // Session 2: Reopen and verify data restored from WAL
    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        assert(db.count() == 2);
        assert(db.get("k1").value() == "v1");
        assert(db.get("k2") == nullopt); // was deleted
        assert(db.get("k3").value() == "v3");
        assert(db.replayedOps() == 4); // 3 SETs + 1 DEL
    }

    fs::remove(wal);
    log_pass("test_wal_persistence");
}

// ─────────────────────────────────────────────────────────────
// 3. CRC32 Checksum & Corrupted WAL Recovery
// ─────────────────────────────────────────────────────────────
void test_crc32_corruption_handling() {
    string wal = "data/test_corrupt.wal";
    fs::remove(wal);

    // Create a valid WAL with 2 keys
    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);
        db.set("valid1", "data1");
        db.set("valid2", "data2");
    }

    // Intentionally append garbage / corrupt bytes at the end of the WAL file
    {
        ofstream out(wal, ios::binary | ios::app);
        // Write invalid marker and random garbage bytes simulating a crash midway
        char garbage[] = "\xAB\x01\x10\x00\x00\x00\x50\x00\x00\x00corrupted_tail_bytes_without_valid_crc";
        out.write(garbage, sizeof(garbage));
    }

    // Startup replay must gracefully ignore corrupted record and retain valid keys
    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        assert(db.get("valid1").value() == "data1");
        assert(db.get("valid2").value() == "data2");
        assert(db.replayedOps() == 2); // only valid records replayed
    }

    fs::remove(wal);
    log_pass("test_crc32_corruption_handling");
}

// ─────────────────────────────────────────────────────────────
// 4. TTL (Time-To-Live) Expiration
// ─────────────────────────────────────────────────────────────
void test_ttl_expiry() {
    string wal = "data/test_ttl.wal";
    fs::remove(wal);

    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        // Set key with 100ms TTL
        db.set("temp", "fast_expire", 100);
        db.set("perm", "permanent_val", -1);

        assert(db.ttl("temp") > 0);
        assert(db.ttl("perm") == -1);

        // Immediately accessible
        assert(db.get("temp").value() == "fast_expire");

        // Wait 150ms for TTL to expire
        this_thread::sleep_for(chrono::milliseconds(150));

        // Now expired: get() returns nullopt and cleans key
        assert(db.get("temp") == nullopt);
        assert(db.ttl("temp") == -2);
        assert(db.exists("temp") == false);
        assert(db.get("perm").value() == "permanent_val");
    }

    fs::remove(wal);
    log_pass("test_ttl_expiry");
}

// ─────────────────────────────────────────────────────────────
// 5. LRU Eviction Policy
// ─────────────────────────────────────────────────────────────
void test_lru_eviction() {
    string wal = "data/test_lru.wal";
    fs::remove(wal);

    {
        KVConfig cfg;
        cfg.wal_path = wal;
        cfg.max_keys = 3; // Cache capacity: 3 keys
        KVStore db(cfg);

        db.set("k1", "v1"); // LRU order: [k1]
        db.set("k2", "v2"); // LRU order: [k2, k1]
        db.set("k3", "v3"); // LRU order: [k3, k2, k1]

        // Access k1 -> moves k1 to most-recently-used: [k1, k3, k2]
        assert(db.get("k1").value() == "v1");

        // Add 4th key -> capacity exceeded, least-recently-used (k2) must be evicted!
        db.set("k4", "v4"); // LRU order: [k4, k1, k3]

        assert(db.count() == 3);
        assert(db.get("k2") == nullopt); // k2 was evicted!
        assert(db.get("k1").value() == "v1");
        assert(db.get("k3").value() == "v3");
        assert(db.get("k4").value() == "v4");

        auto stats = db.stats();
        assert(stats.evictions == 1);
    }

    fs::remove(wal);
    log_pass("test_lru_eviction");
}

// ─────────────────────────────────────────────────────────────
// 6. WAL Compaction Data Integrity
// ─────────────────────────────────────────────────────────────
void test_wal_compaction() {
    string wal = "data/test_compaction.wal";
    fs::remove(wal);

    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        // Generate redundant records: 100 updates to the same key
        for (int i = 0; i < 100; ++i) {
            db.set("counter", to_string(i));
        }
        db.set("static_key", "hello");
        db.set("to_delete", "bye");
        db.del("to_delete");

        auto wal_size_before = db.walSize();

        // Compact WAL
        int64_t saved = db.compact();
        assert(saved > 0);
        auto wal_size_after = db.walSize();
        assert(wal_size_after < wal_size_before);

        // Validate values preserved
        assert(db.get("counter").value() == "99");
        assert(db.get("static_key").value() == "hello");
        assert(db.get("to_delete") == nullopt);
    }

    // Verify compacted file replays correctly on restart
    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        assert(db.count() == 2);
        assert(db.get("counter").value() == "99");
        assert(db.get("static_key").value() == "hello");
    }

    fs::remove(wal);
    log_pass("test_wal_compaction");
}

// ─────────────────────────────────────────────────────────────
// 7. Multi-threaded Concurrency Safety
// ─────────────────────────────────────────────────────────────
void test_concurrency() {
    string wal = "data/test_concur.wal";
    fs::remove(wal);

    {
        KVConfig cfg;
        cfg.wal_path = wal;
        cfg.sync_writes = false;
        KVStore db(cfg);

        const int num_threads = 8;
        const int ops_per_thread = 500;
        vector<thread> workers;

        // Concurrent writers and readers
        for (int t = 0; t < num_threads; ++t) {
            workers.emplace_back([&db, t]() {
                for (int i = 0; i < ops_per_thread; ++i) {
                    string key = "th_" + to_string(t) + "_k_" + to_string(i);
                    db.set(key, "val_" + to_string(i));
                    auto val = db.get(key);
                    assert(val.has_value());
                }
            });
        }

        for (auto& w : workers) {
            w.join();
        }

        assert(db.count() == static_cast<size_t>(num_threads * ops_per_thread));
    }

    fs::remove(wal);
    log_pass("test_concurrency");
}

// ─────────────────────────────────────────────────────────────
// 8. Atomic Transactions (MULTI / EXEC)
// ─────────────────────────────────────────────────────────────
void test_atomic_transactions() {
    string wal = "data/test_tx.wal";
    fs::remove(wal);

    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        db.set("account:A", "100");
        db.set("account:B", "50");

        // Prepare atomic batch: transfer 30 from A to B
        vector<KVStore::TxOp> tx = {
            {KVStore::TxOp::Type::SET, "account:A", "70", -1},
            {KVStore::TxOp::Type::SET, "account:B", "80", -1},
            {KVStore::TxOp::Type::DEL, "old_key", "", -1}
        };

        auto res = db.execTx(tx);
        assert(res.size() == 3);
        assert(res[0] == "OK");
        assert(res[1] == "OK");
        assert(res[2] == ":0"); // key didn't exist

        assert(db.get("account:A").value() == "70");
        assert(db.get("account:B").value() == "80");
    }

    // Verify persisted across restart
    {
        KVConfig cfg;
        cfg.wal_path = wal;
        KVStore db(cfg);

        assert(db.get("account:A").value() == "70");
        assert(db.get("account:B").value() == "80");
    }

    fs::remove(wal);
    log_pass("test_atomic_transactions");
}

int main() {
    cout << "\n  [TEST] Running KVstorage Automated Test Suite\n";
    cout << "  =============================================\n";

    test_basic_crud();
    test_wal_persistence();
    test_crc32_corruption_handling();
    test_ttl_expiry();
    test_lru_eviction();
    test_wal_compaction();
    test_concurrency();
    test_atomic_transactions();

    cout << "\n  [SUCCESS] ALL 8 TEST SUITES PASSED! (0 failures)\n\n";
    return 0;
}
