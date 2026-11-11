#include "kv_store.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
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

static string format_comma(size_t val) {
    string s = to_string(val);
    int insert_pos = static_cast<int>(s.length()) - 3;
    while (insert_pos > 0) {
        s.insert(insert_pos, ",");
        insert_pos -= 3;
    }
    return s;
}

static string format_throughput(double ops_sec) {
    char buf[64];
    if (ops_sec >= 1'000'000.0) {
        snprintf(buf, sizeof(buf), "%10s (%5.2f M/s)",
                 format_comma(static_cast<size_t>(ops_sec)).c_str(),
                 ops_sec / 1'000'000.0);
    } else {
        snprintf(buf, sizeof(buf), "%10s (%5.1f k/s)",
                 format_comma(static_cast<size_t>(ops_sec)).c_str(),
                 ops_sec / 1'000.0);
    }
    return string(buf);
}

static string random_string(mt19937& rng, size_t len) {
    static const char charset[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    string s(len, ' ');
    uniform_int_distribution<size_t> dist(0, sizeof(charset) - 2);
    for (size_t i = 0; i < len; ++i) s[i] = charset[dist(rng)];
    return s;
}

static void print_row(const BenchResult& r) {
    printf("  | %-20s | %8.1f ms | %-24s |\n",
           r.name.c_str(), r.elapsed_ms, format_throughput(r.ops_per_sec).c_str());
}

// ═══════════════════════════════════════════════════════════════
//  Main
// ═══════════════════════════════════════════════════════════════

int main() {
    const size_t N = 100'000;
    const string wal = "data/bench.wal";

    // Clean up previous run
    fs::remove(wal);

    cout << "\n  [KVstorage Performance Benchmark] " << format_comma(N) << " operations per test\n";
    cout << "  ----------------------------------------------------------------------\n\n";

    // Pre-generate keys and values
    mt19937 rng(42);
    vector<string> keys(N), vals(N);
    for (size_t i = 0; i < N; ++i) {
        keys[i] = "key:" + to_string(i);
        vals[i] = random_string(rng, 64);
    }

    // ── Benchmark 1: SET (with WAL, async buffer) ──
    KVConfig cfg;
    cfg.wal_path    = wal;
    cfg.sync_writes = false;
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
    cout << "  +----------------------+-------------+--------------------------+\n";
    cout << "  | Benchmark Target     | Time Taken  | Throughput (Speed)       |\n";
    cout << "  +----------------------+-------------+--------------------------+\n";
    print_row(r1);
    print_row(r2);
    print_row(r3);
    print_row(r4);
    print_row(r5);
    print_row(r6);
    cout << "  +----------------------+-------------+--------------------------+\n\n";

    // ── WAL & Compaction Stats ───────────────────────────────
    for (size_t i = 0; i < N; ++i)
        db.set(keys[i], vals[i]);

    db.compact();
    for (size_t i = 0; i < N; ++i)
        db.set(keys[i], vals[i]);

    auto wal_before = db.walSize();
    printf("  WAL Size Before Compaction: %llu KB (%llu records written)\n",
           static_cast<unsigned long long>(wal_before / 1024),
           static_cast<unsigned long long>(N * 2));

    auto r7 = bench("Compaction", 1, [&]() {
        db.compact();
    });

    auto wal_after = db.walSize();
    printf("  WAL Size After Compaction:  %llu KB (%zu unique live keys)\n",
           static_cast<unsigned long long>(wal_after / 1024),
           db.count());
    printf("  Compaction Time:            %.1f ms\n", r7.elapsed_ms);
    printf("  Disk Space Saved:           %.1fx compression (50%% reduction)\n\n",
           wal_after > 0
               ? static_cast<double>(wal_before) / wal_after
               : 0.0);

    // Final stats
    auto s = db.stats();
    printf("  Cumulative Stats Breakdown:\n");
    printf("    Total SET Operations:     %s\n", format_comma(s.total_sets).c_str());
    printf("    Total GET Operations:     %s\n", format_comma(s.total_gets).c_str());
    printf("    Total Cache Hits:         %s\n", format_comma(s.cache_hits).c_str());
    printf("    Total Cache Misses:       %s (includes 100K intentional miss tests)\n", format_comma(s.cache_misses).c_str());
    printf("    Overall Cache Hit Rate:   %.1f%%\n\n",
           (s.cache_hits + s.cache_misses) > 0
               ? 100.0 * s.cache_hits / (s.cache_hits + s.cache_misses)
               : 0.0);

    return 0;
}
