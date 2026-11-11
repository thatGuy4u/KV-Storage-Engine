"""
KVstorage Python Test Client
Connects to the KVstorage TCP Server over 127.0.0.1:6380
Works with Python 3 (standard library only, zero dependencies)
"""

import socket
import sys
import time

def send_command(sock, cmd_str):
    print(f"\n>>> {cmd_str}")
    sock.sendall((cmd_str + "\r\n").encode("utf-8"))
    
    # Receive response
    data = sock.recv(4096).decode("utf-8")
    print(f"<<< {data.strip()}")
    return data

def main():
    host = "127.0.0.1"
    port = 6380

    print("=" * 60)
    print("  Connecting to KVstorage TCP Server at 127.0.0.1:6380...")
    print("=" * 60)

    try:
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.connect((host, port))
            print("  [Connected successfully!]\n")

            # 1. Ping
            send_command(s, "PING")

            # 2. Basic SET & GET
            send_command(s, 'SET user "Aman Kumar"')
            send_command(s, "GET user")

            # 3. SET with TTL (10 seconds)
            send_command(s, "SET session_token auth_987654321 EX 10")
            send_command(s, "TTL session_token")
            send_command(s, "GET session_token")

            # 4. Exists & Count
            send_command(s, "EXISTS user")
            send_command(s, "DBSIZE")
            send_command(s, "KEYS")

            # 5. Server Stats / Info
            send_command(s, "INFO")

            # 6. Delete
            send_command(s, "DEL user")
            send_command(s, "GET user")

            # 7. Quit
            send_command(s, "QUIT")

        print("\n" + "=" * 60)
        print("  All client network commands executed successfully!")
        print("=" * 60)

    except ConnectionRefusedError:
        print(f"\n[ERROR] Could not connect to {host}:{port}!")
        print("Please start the server first in another terminal using:")
        print("  .\\kvserver.exe")
        sys.exit(1)

if __name__ == "__main__":
    main()

