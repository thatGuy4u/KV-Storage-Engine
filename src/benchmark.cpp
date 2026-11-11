#include "kv_store.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace std;
namespace fs = filesystem;

// ═══════════════════════════════════════════════════════════════
//  Benchmark Harness
// ═══════════════════════════════════════════════════════════════

struct BenchResult {
    string name;
    size_t ops;
    double elapsed_ms;
    double ops_per_sec;
};

template<typename Func>
static BenchResult bench(const string& name, size_t ops, Func&& fn) {
    auto t0 = chrono::high_resolution_clock::now();
    fn();
    auto t1 = chrono::high_resolution_clock::now();
    double ms = chrono::duration<double, milli>(t1 - t0).count();
    double ops_sec = (ms > 0.0) ? ops / (ms / 1000.0) : 0.0;
    return {name, ops, ms, ops_sec};
}

static string random_string(mt19937& rng, size_t len) {
    static const char charset[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    string s(len, ' ');
    uniform_int_distribution<size_t> dist(0, sizeof(charset) - 2);
    for (size_t i = 0; i < len; ++i) s[i] = charset[dist(rng)];
    return s;
}

static void print_row(const BenchResult& r) {
    printf("  | %-22s | %10.1f ms | %12.0f |\n",
           r.name.c_str(), r.elapsed_ms, r.ops_per_sec);
}

// ═══════════════════════════════════════════════════════════════
//  Main
// ═══════════════════════════════════════════════════════════════

int main() {
    const size_t N = 100'000;
    const string wal = "data/bench.wal";

    // Clean up previous run
    fs::remove(wal);

    cout << "\n  ⚡ KVstorage Benchmark — " << N << " ops per test\n";
    cout << "  ──────────────────────────────────────────────────────\n\n";

    // Pre-generate keys and values
    mt19937 rng(42);
    vector<string> keys(N), vals(N);
    for (size_t i = 0; i < N; ++i) {
        keys[i] = "key:" + to_string(i);
        vals[i] = random_string(rng, 64);
    }

    // ── Benchmark 1: SET (with WAL, sync off for throughput) ──
    KVConfig cfg;
    cfg.wal_path    = wal;
    cfg.sync_writes = false;  // async WAL for max throughput
    KVStore db(cfg);

    auto r1 = bench("SET (sequential)", N, [&]() {
        for (size_t i = 0; i < N; ++i)
            db.set(keys[i], vals[i]);
    });

    // ── Benchmark 2: GET (100% hits) ─────────────────────────
    auto r2 = bench("GET (100% hits)", N, [&]() {
        for (size_t i = 0; i < N; ++i)
            db.get(keys[i]);
    });

    // ── Benchmark 3: GET (100% misses) ───────────────────────
    auto r3 = bench("GET (100% misses)", N, [&]() {
        for (size_t i = 0; i < N; ++i)
            db.get("miss:" + to_string(i));
    });

    // ── Benchmark 4: Mixed 80% read / 20% write ─────────────
    uniform_int_distribution<size_t> key_dist(0, N - 1);
    uniform_real_distribution<double> op_dist(0.0, 1.0);

    auto r4 = bench("Mixed (80R / 20W)", N, [&]() {
        for (size_t i = 0; i < N; ++i) {
            size_t idx = key_dist(rng);
            if (op_dist(rng) < 0.8)
                db.get(keys[idx]);
            else
                db.set(keys[idx], vals[idx]);
        }
    });

    // ── Benchmark 5: SET with TTL ────────────────────────────
    auto r5 = bench("SET + TTL (10s)", N, [&]() {
        for (size_t i = 0; i < N; ++i)
            db.set(keys[i], vals[i], 10000);  // 10 sec TTL
    });

    // ── Benchmark 6: DEL ─────────────────────────────────────
    auto r6 = bench("DEL (sequential)", N, [&]() {
        for (size_t i = 0; i < N; ++i)
            db.del(keys[i]);
    });

    // ── Print Results ────────────────────────────────────────
    cout << "  +------------------------+--------------+--------------+\n";
    cout << "  | Benchmark              | Time         | Throughput   |\n";
    cout << "  +------------------------+--------------+--------------+\n";
    print_row(r1);
    print_row(r2);
    print_row(r3);
    print_row(r4);
    print_row(r5);
    print_row(r6);
    cout << "  +------------------------+--------------+--------------+\n\n";

    // ── WAL & Compaction Stats ───────────────────────────────
    // Re-populate for compaction test
    for (size_t i = 0; i < N; ++i)
        db.set(keys[i], vals[i]);

    // Force flush so walSize() reflects buffered writes
    db.compact();  // compaction flushes internally
    for (size_t i = 0; i < N; ++i)
        db.set(keys[i], vals[i]);

    auto wal_before = db.walSize();
    printf("  WAL size before compaction: %llu KB (%llu records)\n",
           static_cast<unsigned long long>(wal_before / 1024),
           static_cast<unsigned long long>(N));

    auto r7 = bench("Compaction", 1, [&]() {
        db.compact();
    });

    auto wal_after = db.walSize();
    printf("  WAL size after compaction:  %llu KB (%zu live keys)\n",
           static_cast<unsigned long long>(wal_after / 1024),
           db.count());
    printf("  Compaction time:           %.1f ms\n", r7.elapsed_ms);
    printf("  Compression ratio:         %.1fx\n\n",
           wal_after > 0
               ? static_cast<double>(wal_before) / wal_after
               : 0.0);

    // Final stats
    auto s = db.stats();
    printf("  Engine Stats:\n");
    printf("    Total SETs:       %zu\n", s.total_sets);
    printf("    Total GETs:       %zu\n", s.total_gets);
    printf("    Cache Hit Rate:   %.1f%%\n",
           (s.cache_hits + s.cache_misses) > 0
               ? 100.0 * s.cache_hits / (s.cache_hits + s.cache_misses)
               : 0.0);
    printf("    Evictions:        %zu\n", s.evictions);
    printf("    Expirations:      %zu\n\n", s.expirations);

    return 0;
}
