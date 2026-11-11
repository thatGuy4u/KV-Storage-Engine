#include "kv_store.h"

#include <algorithm>
#include <iostream>
#include <sstream>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace std;

// ═══════════════════════════════════════════════════════════════
//  Helpers
// ═══════════════════════════════════════════════════════════════

static string to_upper(string s) {
    transform(s.begin(), s.end(), s.begin(), ::toupper);
    return s;
}

/// Parse a possibly-quoted value from the stream.
///   SET name Rahul        → "Rahul"
///   SET name "Rahul Kumar" → "Rahul Kumar"
static string parse_value(istringstream& stream) {
    stream >> ws;
    if (stream.peek() == '"') {
        stream.get();  // consume opening quote
        string val;
        getline(stream, val, '"');
        return val;
    }
    // Unquoted — read the next token only (stop before EX/PX flags)
    string val;
    stream >> val;
    return val;
}

static string format_bytes(uintmax_t bytes) {
    if (bytes < 1024)        return to_string(bytes) + " B";
    if (bytes < 1024 * 1024) return to_string(bytes / 1024) + " KB";
    return to_string(bytes / (1024 * 1024)) + " MB";
}

// ═══════════════════════════════════════════════════════════════
//  Help Text
// ═══════════════════════════════════════════════════════════════

static void print_help() {
    cout << R"(
  +--------------------------------------------------------------+
  |                  KVstorage v1.0 - Commands                   |
  +--------------------------------------------------------------+
  |                                                              |
  |  SET key value [EX secs | PX ms]                             |
  |      Store a key-value pair, optionally with a TTL.          |
  |      EX = seconds, PX = milliseconds until expiry.           |
  |                                                              |
  |  GET key           Retrieve a value                          |
  |  DEL key           Delete a key                              |
  |  EXISTS key        Check if key exists                       |
  |  TTL key           Remaining TTL in ms (-1=none, -2=gone)    |
  |                                                              |
  |  KEYS              List all keys                             |
  |  SCAN [prefix]     Find keys by prefix with values           |
  |  COUNT             Number of entries                         |
  |  CLEAR             Remove all entries                        |
  |                                                              |
  |  STATS             Show engine statistics                    |
  |  COMPACT           Shrink the WAL log file                   |
  |  HELP              Show this help                            |
  |  EXIT / QUIT       Quit                                      |
  |                                                              |
  +--------------------------------------------------------------+
)" << endl;
}

// ═══════════════════════════════════════════════════════════════
//  REPL
// ═══════════════════════════════════════════════════════════════

int main() {
#ifdef _WIN32
    // Enable UTF-8 code page on Windows console
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

    KVConfig config;
    config.wal_path = "data/kvstore.wal";

    KVStore db(config);

    cout << "\n  [KVstorage v1.0] Mini Key-Value Database Engine\n";
    cout << "  Features: Binary WAL | CRC32 | Thread-safe | TTL | LRU\n";

    if (db.replayedOps() > 0) {
        cout << "  [*] Recovered: " << db.count() << " keys from "
             << db.replayedOps() << " WAL records ("
             << format_bytes(db.walSize()) << ")\n";
    } else {
        cout << "  [*] Fresh database - no previous data found.\n";
    }
    cout << "  Type HELP for commands.\n\n";

    string line;
    while (true) {
        cout << "kvstore> ";
        if (!getline(cin, line)) {
            cout << "\nBye!\n";
            break;
        }
        if (line.empty() || line.find_first_not_of(" \t") == string::npos)
            continue;

        istringstream stream(line);
        string cmd;
        stream >> cmd;
        cmd = to_upper(cmd);

        // ── SET key value [EX secs | PX ms] ──────────────────
        if (cmd == "SET") {
            string key;
            stream >> key;
            if (key.empty()) {
                cout << "(error) Usage: SET key value [EX secs | PX ms]\n";
                continue;
            }
            // Check that a value was provided after the key
            stream >> ws;
            if (stream.eof()) {
                cout << "(error) Usage: SET key value [EX secs | PX ms]\n";
                continue;
            }
            string value = parse_value(stream);

            // Parse optional TTL flags
            int64_t ttl_ms = -1;
            string flag;
            if (stream >> flag) {
                flag = to_upper(flag);
                int64_t amount = 0;
                if (stream >> amount && amount > 0) {
                    if (flag == "EX")      ttl_ms = amount * 1000;  // seconds → ms
                    else if (flag == "PX") ttl_ms = amount;         // already ms
                    else cout << "(warn) Unknown flag: " << flag << ", ignoring TTL\n";
                }
            }

            bool was_new = db.set(key, value, ttl_ms);
            cout << "OK";
            if (!was_new) cout << " (updated)";
            if (ttl_ms > 0) cout << " [TTL: " << ttl_ms << "ms]";
            cout << "\n";
        }

        // ── GET key ──────────────────────────────────────────
        else if (cmd == "GET") {
            string key;
            stream >> key;
            if (key.empty()) { cout << "(error) Usage: GET key\n"; continue; }

            auto result = db.get(key);
            if (result.has_value())
                cout << "\"" << result.value() << "\"\n";
            else
                cout << "(nil)\n";
        }

        // ── DEL key ──────────────────────────────────────────
        else if (cmd == "DEL") {
            string key;
            stream >> key;
            if (key.empty()) { cout << "(error) Usage: DEL key\n"; continue; }
            cout << "(integer) " << (db.del(key) ? 1 : 0) << "\n";
        }

        // ── EXISTS key ───────────────────────────────────────
        else if (cmd == "EXISTS") {
            string key;
            stream >> key;
            if (key.empty()) { cout << "(error) Usage: EXISTS key\n"; continue; }
            cout << "(integer) " << (db.exists(key) ? 1 : 0) << "\n";
        }

        // ── TTL key ──────────────────────────────────────────
        else if (cmd == "TTL") {
            string key;
            stream >> key;
            if (key.empty()) { cout << "(error) Usage: TTL key\n"; continue; }

            int64_t remaining = db.ttl(key);
            if (remaining == -2)
                cout << "(integer) -2  (key not found or expired)\n";
            else if (remaining == -1)
                cout << "(integer) -1  (no expiry)\n";
            else
                cout << "(integer) " << remaining << " ms remaining\n";
        }

        // ── KEYS ─────────────────────────────────────────────
        else if (cmd == "KEYS") {
            auto all = db.keys();
            if (all.empty()) {
                cout << "(empty list)\n";
            } else {
                for (size_t i = 0; i < all.size(); ++i)
                    cout << i + 1 << ") \"" << all[i] << "\"\n";
            }
        }

        // ── SCAN [prefix] ────────────────────────────────────
        else if (cmd == "SCAN") {
            string prefix;
            stream >> prefix;
            size_t limit = 100;
            stream >> limit;

            auto matches = db.scan(prefix, limit);
            if (matches.empty()) {
                cout << "(empty list)\n";
            } else {
                for (size_t i = 0; i < matches.size(); ++i)
                    cout << i + 1 << ") \"" << matches[i].first << "\" -> \"" << matches[i].second << "\"\n";
            }
        }

        // ── COUNT ────────────────────────────────────────────
        else if (cmd == "COUNT") {
            cout << "(integer) " << db.count() << "\n";
        }

        // ── CLEAR ────────────────────────────────────────────
        else if (cmd == "CLEAR") {
            db.clear();
            cout << "OK - all entries removed\n";
        }

        // ── STATS ────────────────────────────────────────────
        else if (cmd == "STATS") {
            auto s = db.stats();
            double hit_rate = (s.cache_hits + s.cache_misses > 0)
                ? 100.0 * s.cache_hits / (s.cache_hits + s.cache_misses) : 0.0;

            // Pre-format string values for consistent column alignment
            char hr_str[32];
            snprintf(hr_str, sizeof(hr_str), "%.1f%%", hit_rate);
            string wal_str = format_bytes(s.wal_size);

            cout << "\n"
                << "  +-------------------------------------+\n"
                << "  |          Engine Statistics          |\n"
                << "  +-------------------------------------+\n";
            printf("  |  %-13s%-21zu |\n", "Keys:", s.total_keys);
            printf("  |  %-13s%-21zu |\n", "SETs:", s.total_sets);
            printf("  |  %-13s%-21zu |\n", "GETs:", s.total_gets);
            printf("  |  %-13s%-21zu |\n", "DELs:", s.total_dels);
            printf("  |  %-13s%-21zu |\n", "Hits:", s.cache_hits);
            printf("  |  %-13s%-21zu |\n", "Misses:", s.cache_misses);
            printf("  |  %-13s%-21s |\n", "Hit Rate:", hr_str);
            printf("  |  %-13s%-21zu |\n", "Evictions:", s.evictions);
            printf("  |  %-13s%-21zu |\n", "Expirations:", s.expirations);
            printf("  |  %-13s%-21s |\n", "WAL Size:", wal_str.c_str());
            cout << "  +-------------------------------------+\n\n";
        }

        // ── COMPACT ──────────────────────────────────────────
        else if (cmd == "COMPACT") {
            auto before = db.walSize();
            auto saved  = db.compact();
            auto after  = db.walSize();
            cout << "OK - WAL compacted: " << format_bytes(before)
                 << " -> " << format_bytes(after)
                 << " (saved " << format_bytes(saved > 0 ? saved : 0) << ")\n";
        }

        // ── HELP ─────────────────────────────────────────────
        else if (cmd == "HELP") {
            print_help();
        }

        // ── EXIT ─────────────────────────────────────────────
        else if (cmd == "EXIT" || cmd == "QUIT") {
            cout << "Bye!\n";
            break;
        }

        // ── Unknown ──────────────────────────────────────────
        else {
            cout << "(error) Unknown command: " << cmd
                 << ". Type HELP for commands.\n";
        }
    }

    return 0;
}
