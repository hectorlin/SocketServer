# SocketServer

C++20 TCP socket server built with Meyer’s singletons and a service locator.

## Requirements

- CMake ≥ 3.20
- C++20 compiler (Apple Clang 16+ / GCC 11+ / Clang 14+)
- POSIX sockets (`poll`, non-blocking I/O)

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Binary: `build/socket_server`

## Run

```bash
./build/socket_server [--host 0.0.0.0] [--port 8080] [--backlog 128] [--max-clients 1024]
```

| Flag | Default | Description |
|------|---------|-------------|
| `--host` | `0.0.0.0` | Bind address |
| `--port` | `8080` | Listen port |
| `--backlog` | `128` | `listen()` backlog |
| `--max-clients` | `1024` | Max concurrent clients |
| `-h` / `--help` | | Show usage |

Stop with `Ctrl+C` (SIGINT / SIGTERM).

## Test client

```bash
printf 'hello\n' | nc 127.0.0.1 8080
```

Expected:

```text
WELCOME SocketServer C++20
hello
```

The server echoes received data back to the client.

## Architecture

| Component | Role |
|-----------|------|
| `Singleton<T>` | Thread-safe Meyer singleton + `SingletonLike` concept |
| `IService` | `init` / `shutdown` / `is_running` contract |
| `ServiceLocator` | Registers services; init in order, shutdown reverse |
| `LoggerService` | Thread-safe `std::format` logging |
| `ConfigService` | Host/port/options + CLI parsing |
| `ConnectionManagerService` | Client sessions + message handler callback |
| `SocketServerService` | Non-blocking TCP accept/read loop via `poll` |

Entry point: `src/server.cpp`

## Project layout

```text
SocketServer/
├── CMakeLists.txt
├── include/
│   ├── core/          # Singleton, IService, ServiceLocator
│   └── services/      # Logger, Config, ConnectionManager, SocketServer
└── src/
    ├── server.cpp
    └── services/
        └── SocketServerService.cpp
```
