#include "kv_store.h"

#include <algorithm>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>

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
  ╔══════════════════════════════════════════════════════════════╗
  ║              KVstorage v1.0 — Commands                     ║
  ╠══════════════════════════════════════════════════════════════╣
  ║                                                            ║
  ║  SET key value [EX secs | PX ms]                           ║
  ║      Store a key-value pair, optionally with a TTL.        ║
  ║      EX = seconds, PX = milliseconds until expiry.         ║
  ║                                                            ║
  ║  GET key           Retrieve a value                        ║
  ║  DEL key           Delete a key                            ║
  ║  EXISTS key        Check if key exists                     ║
  ║  TTL key           Remaining TTL in ms (-1=none, -2=gone)  ║
  ║                                                            ║
  ║  KEYS              List all keys                           ║
  ║  COUNT             Number of entries                       ║
  ║  CLEAR             Remove all entries                      ║
  ║                                                            ║
  ║  STATS             Show engine statistics                  ║
  ║  COMPACT           Shrink the WAL log file                 ║
  ║  HELP              Show this help                          ║
  ║  EXIT / QUIT       Quit                                    ║
  ║                                                            ║
  ╚══════════════════════════════════════════════════════════════╝
)" << endl;
}

// ═══════════════════════════════════════════════════════════════
//  REPL
// ═══════════════════════════════════════════════════════════════

int main() {
    KVConfig config;
    config.wal_path = "data/kvstore.wal";

    KVStore db(config);

    cout << "\n  \xF0\x9F\x97\x84\xEF\xB8\x8F  KVstorage v1.0 — Mini Key-Value Database Engine\n";
    cout << "  Features: Binary WAL | CRC32 | Thread-safe | TTL | LRU\n";

    if (db.replayedOps() > 0) {
        cout << "  \xE2\x99\xBB\xEF\xB8\x8F  Recovered: " << db.count() << " keys from "
             << db.replayedOps() << " WAL records ("
             << format_bytes(db.walSize()) << ")\n";
    } else {
        cout << "  \xE2\x9C\xA8 Fresh database — no previous data found.\n";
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
            string value = parse_value(stream);
            if (value.empty()) {
                cout << "(error) Usage: SET key value [EX secs | PX ms]\n";
                continue;
            }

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

        // ── COUNT ────────────────────────────────────────────
        else if (cmd == "COUNT") {
            cout << "(integer) " << db.count() << "\n";
        }

        // ── CLEAR ────────────────────────────────────────────
        else if (cmd == "CLEAR") {
            db.clear();
            cout << "OK — all entries removed\n";
        }

        // ── STATS ────────────────────────────────────────────
        else if (cmd == "STATS") {
            auto s = db.stats();
            double hit_rate = (s.cache_hits + s.cache_misses > 0)
                ? 100.0 * s.cache_hits / (s.cache_hits + s.cache_misses) : 0.0;

            cout << "\n"
                << "  ┌─────────────────────────────────────┐\n"
                << "  │        Engine Statistics             │\n"
                << "  ├─────────────────────────────────────┤\n";
            printf("  │  Keys:       %-22zu │\n", s.total_keys);
            printf("  │  SETs:       %-22zu │\n", s.total_sets);
            printf("  │  GETs:       %-22zu │\n", s.total_gets);
            printf("  │  DELs:       %-22zu │\n", s.total_dels);
            printf("  │  Hits:       %-22zu │\n", s.cache_hits);
            printf("  │  Misses:     %-22zu │\n", s.cache_misses);
            printf("  │  Hit Rate:   %-20.1f%% │\n", hit_rate);
            printf("  │  Evictions:  %-22zu │\n", s.evictions);
            printf("  │  Expirations:%-22zu │\n", s.expirations);
            cout << "  │  WAL Size:   " << left << setw(22)
                 << format_bytes(s.wal_size) << " │\n";
            cout << "  └─────────────────────────────────────┘\n\n";
        }

        // ── COMPACT ──────────────────────────────────────────
        else if (cmd == "COMPACT") {
            auto before = db.walSize();
            auto saved  = db.compact();
            auto after  = db.walSize();
            cout << "OK — WAL compacted: " << format_bytes(before)
                 << " → " << format_bytes(after)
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
