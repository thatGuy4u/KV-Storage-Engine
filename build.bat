@echo off
setlocal

rem Check if g++ is in PATH, otherwise fallback to standard MinGW64 path
where g++ >nul 2>nul
if %ERRORLEVEL% EQU 0 (
    set GXX=g++
) else if exist "C:\msys64\mingw64\bin\g++.exe" (
    set GXX=C:\msys64\mingw64\bin\g++.exe
) else (
    echo [ERROR] g++ compiler not found! Please ensure MinGW / g++ is installed.
    exit /b 1
)

echo Building KVstorage using: %GXX%
echo [1/4] Compiling kvstore.exe (Interactive REPL)...
%GXX% -std=c++23 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/main.cpp -o kvstore.exe
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile kvstore.exe
    exit /b 1
)

echo [2/4] Compiling kvbench.exe (Performance Benchmark)...
%GXX% -std=c++23 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/benchmark.cpp -o kvbench.exe
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile kvbench.exe
    exit /b 1
)

echo [3/4] Compiling kvtest.exe (Automated Unit Tests)...
%GXX% -std=c++23 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp tests/test_kvstore.cpp -o kvtest.exe
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile kvtest.exe
    exit /b 1
)

echo [4/4] Compiling kvserver.exe (TCP Mini-Redis Server)...
%GXX% -std=c++23 -O2 -Wall -Wextra -Iinclude src/kv_store.cpp src/server.cpp -lws2_32 -o kvserver.exe
if %ERRORLEVEL% NEQ 0 (
    echo [ERROR] Failed to compile kvserver.exe
    exit /b 1
)

echo.
echo [SUCCESS] Build completed successfully!
echo Run '.\kvstore.exe'  to launch the interactive database CLI.
echo Run '.\kvserver.exe' to launch the TCP Network Database Server (port 6380).
echo Run '.\kvbench.exe'  to execute the performance benchmark.
echo Run '.\kvtest.exe'   to run the automated test suite.

