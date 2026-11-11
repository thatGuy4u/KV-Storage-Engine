#include "kv_store.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define CLOSE_SOCKET(s) closesocket(s)
#define IS_INVALID_SOCKET(s) ((s) == INVALID_SOCKET)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_t;
#define CLOSE_SOCKET(s) close(s)
#define IS_INVALID_SOCKET(s) ((s) < 0)
#endif

using namespace std;

static atomic<bool> server_running{true};

static string to_upper(string s) {
    transform(s.begin(), s.end(), s.begin(), ::toupper);
    return s;
}

static string parse_value(istringstream& stream) {
    stream >> ws;
    if (stream.peek() == '"') {
        stream.get();
        string val;
        getline(stream, val, '"');
        return val;
    }
    string val;
    stream >> val;
    return val;
}

static string handle_command(KVStore& db, const string& raw_line) {
    // Strip trailing \r or \n
    string line = raw_line;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' || isspace(line.back()))) {
        line.pop_back();
    }
    if (line.empty()) return "";

    istringstream stream(line);
    string cmd;
    stream >> cmd;
    cmd = to_upper(cmd);

    if (cmd == "PING") {
        return "+PONG\r\n";
    }

    if (cmd == "SET") {
        string key;
        stream >> key;
        if (key.empty()) return "-ERR syntax error (Usage: SET key value [EX s | PX ms])\r\n";

        stream >> ws;
        if (stream.eof()) return "-ERR syntax error (Usage: SET key value [EX s | PX ms])\r\n";

        string val = parse_value(stream);

        int64_t ttl_ms = -1;
        string flag;
        if (stream >> flag) {
            flag = to_upper(flag);
            int64_t amount = 0;
            if (stream >> amount && amount > 0) {
                if (flag == "EX")      ttl_ms = amount * 1000;
                else if (flag == "PX") ttl_ms = amount;
            }
        }

        db.set(key, val, ttl_ms);
        return "+OK\r\n";
    }

    if (cmd == "GET") {
        string key;
        stream >> key;
        if (key.empty()) return "-ERR syntax error (Usage: GET key)\r\n";

        auto res = db.get(key);
        if (!res.has_value()) return "$-1\r\n"; // Redis nil
        return "$" + to_string(res.value().size()) + "\r\n" + res.value() + "\r\n";
    }

    if (cmd == "DEL") {
        string key;
        stream >> key;
        if (key.empty()) return "-ERR syntax error (Usage: DEL key)\r\n";
        bool ok = db.del(key);
        return ":" + to_string(ok ? 1 : 0) + "\r\n";
    }

    if (cmd == "EXISTS") {
        string key;
        stream >> key;
        if (key.empty()) return "-ERR syntax error (Usage: EXISTS key)\r\n";
        return ":" + to_string(db.exists(key) ? 1 : 0) + "\r\n";
    }

    if (cmd == "TTL") {
        string key;
        stream >> key;
        if (key.empty()) return "-ERR syntax error (Usage: TTL key)\r\n";
        return ":" + to_string(db.ttl(key)) + "\r\n";
    }

    if (cmd == "COUNT" || cmd == "DBSIZE") {
        return ":" + to_string(db.count()) + "\r\n";
    }

    if (cmd == "KEYS") {
        auto all = db.keys();
        string out = "*" + to_string(all.size()) + "\r\n";
        for (const auto& k : all) {
            out += "$" + to_string(k.size()) + "\r\n" + k + "\r\n";
        }
        return out;
    }

    if (cmd == "SCAN") {
        string prefix;
        stream >> prefix;
        size_t limit = 100;
        stream >> limit;

        auto matches = db.scan(prefix, limit);
        string out = "*" + to_string(matches.size() * 2) + "\r\n";
        for (const auto& [k, v] : matches) {
            out += "$" + to_string(k.size()) + "\r\n" + k + "\r\n";
            out += "$" + to_string(v.size()) + "\r\n" + v + "\r\n";
        }
        return out;
    }

    if (cmd == "CLEAR" || cmd == "FLUSHALL") {
        db.clear();
        return "+OK\r\n";
    }

    if (cmd == "COMPACT") {
        int64_t saved = db.compact();
        return "+OK compacted (saved " + to_string(saved) + " bytes)\r\n";
    }

    if (cmd == "STATS" || cmd == "INFO") {
        auto s = db.stats();
        ostringstream oss;
        oss << "# KVstorage Server Stats\r\n"
            << "keys:" << s.total_keys << "\r\n"
            << "total_sets:" << s.total_sets << "\r\n"
            << "total_gets:" << s.total_gets << "\r\n"
            << "total_dels:" << s.total_dels << "\r\n"
            << "hits:" << s.cache_hits << "\r\n"
            << "misses:" << s.cache_misses << "\r\n"
            << "evictions:" << s.evictions << "\r\n"
            << "expirations:" << s.expirations << "\r\n"
            << "wal_size_bytes:" << s.wal_size << "\r\n";
        string info = oss.str();
        return "$" + to_string(info.size()) + "\r\n" + info + "\r\n";
    }

    if (cmd == "QUIT") {
        return "+BYE\r\n";
    }

    return "-ERR unknown command '" + cmd + "'\r\n";
}

static void handle_client(socket_t client_sock, KVStore& db) {
    char buffer[4096];
    string accumulated;

    while (server_running) {
        int bytes = recv(client_sock, buffer, sizeof(buffer) - 1, 0);
        if (bytes <= 0) break; // Client disconnected or error

        buffer[bytes] = '\0';
        accumulated.append(buffer, bytes);

        size_t pos;
        while ((pos = accumulated.find('\n')) != string::npos) {
            string line = accumulated.substr(0, pos);
            accumulated.erase(0, pos + 1);

            string response = handle_command(db, line);
            if (!response.empty()) {
                send(client_sock, response.c_str(), static_cast<int>(response.size()), 0);
            }

            if (line.rfind("QUIT", 0) == 0 || line.rfind("quit", 0) == 0) {
                CLOSE_SOCKET(client_sock);
                return;
            }
        }
    }

    CLOSE_SOCKET(client_sock);
}

int main(int argc, char* argv[]) {
    int port = 6380;
    if (argc > 1) {
        port = atoi(argv[1]);
        if (port <= 0 || port > 65535) port = 6380;
    }

#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        cerr << "[ERROR] WSAStartup failed.\n";
        return 1;
    }
#endif

    KVConfig cfg;
    cfg.wal_path = "data/server.wal";
    KVStore db(cfg);

    socket_t server_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (IS_INVALID_SOCKET(server_sock)) {
        cerr << "[ERROR] Failed to create socket.\n";
#ifdef _WIN32
        WSACleanup();
#endif
        return 1;
    }

    // Set reuse address
    int opt = 1;
    setsockopt(server_sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(static_cast<uint16_t>(port));
    server_addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(server_sock, reinterpret_cast<sockaddr*>(&server_addr), sizeof(server_addr)) != 0) {
        cerr << "[ERROR] Bind failed on port " << port << ".\n";
        CLOSE_SOCKET(server_sock);
#ifdef _WIN32
        WSACleanup();
#endif
        return 1;
    }

    if (listen(server_sock, 128) != 0) {
        cerr << "[ERROR] Listen failed.\n";
        CLOSE_SOCKET(server_sock);
#ifdef _WIN32
        WSACleanup();
#endif
        return 1;
    }

    cout << "\n  +-------------------------------------------------------------+\n";
    cout << "  |     [KVstorage TCP Server] Mini-Redis Database Engine       |\n";
    cout << "  +-------------------------------------------------------------+\n";
    cout << "  [*] Ready! Listening on 127.0.0.1:" << port << "\n";
    cout << "  [*] Protocol: RESP / Redis compatible (SET, GET, DEL, PING...)\n";
    cout << "  [*] Thread-safe multithreaded client concurrency active\n";
    cout << "  [*] Press Ctrl+C in this terminal to shutdown.\n\n";

    while (server_running) {
        sockaddr_in client_addr{};
#ifdef _WIN32
        int client_len = sizeof(client_addr);
#else
        socklen_t client_len = sizeof(client_addr);
#endif
        socket_t client_sock = accept(server_sock, reinterpret_cast<sockaddr*>(&client_addr), &client_len);
        if (IS_INVALID_SOCKET(client_sock)) {
            if (!server_running) break;
            continue;
        }

        char ip_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &(client_addr.sin_addr), ip_str, INET_ADDRSTRLEN);
        cout << "  [+] Client connected: " << ip_str << ":" << ntohs(client_addr.sin_port) << "\n";

        // Handle each client concurrently on a separate thread
        thread client_thread(handle_client, client_sock, ref(db));
        client_thread.detach();
    }

    CLOSE_SOCKET(server_sock);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}

