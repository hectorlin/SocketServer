# SocketServer

C++20 TCP socket server built with Meyer’s singletons and a service locator.

## Requirements

- CMake ≥ 3.20
- C++20 compiler (Apple Clang 16+ / GCC 11+ / Clang 14+)
- POSIX sockets (`poll`, non-blocking I/O)
- Python 3 (optional, for the latency bench driver)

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

On shutdown the server prints latency percentiles and writes `latency_report.json` in the working directory.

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

## Latency report

`LatencyService` records **internal handle latency**: time from after `recv()` returns through message dispatch and `send_all()` complete.

On shutdown you get console stats, for example:

```text
latency samples=3000 min=1.96us p50=2.71us p90=3.25us p99=5.00us max=68.00us mean=2.90us
wrote latency_report.json (3000 samples)
```

And a JSON file:

```json
{
  "metric": "internal_handle_latency_us",
  "definition": "recv() return -> send_all() complete",
  "samples": 3000,
  "min_us": 1.959,
  "p50_us": 2.709,
  "p90_us": 3.25,
  "p99_us": 5.00042,
  "max_us": 68,
  "mean_us": 2.9033,
  "stddev_us": 1.81213,
  "histogram": [ ... ]
}
```

### Localhost benchmark

```bash
# terminal 1
./build/socket_server --port 19090

# terminal 2
python3 scripts/bench_latency.py 19090 3000

# then Ctrl+C the server → inspect latency_report.json
```

`scripts/bench_latency.py [port] [count]` also prints **client loopback RTT** percentiles (includes kernel/network overhead).

Example localhost result (3000 probes, 1 connection):

| Metric | p50 | p99 | mean |
|--------|-----|-----|------|
| Internal handle (µs) | 2.71 | 5.00 | 2.90 |
| Client RTT (µs) | 16.00 | 52.21 | 20.64 |

## Architecture

| Component | Role |
|-----------|------|
| `Singleton<T>` | Thread-safe Meyer singleton + `SingletonLike` concept |
| `IService` | `init` / `shutdown` / `is_running` contract |
| `ServiceLocator` | Registers services; init in order, shutdown reverse |
| `LoggerService` | Thread-safe `std::format` logging |
| `ConfigService` | Host/port/options + CLI parsing |
| `LatencyService` | Internal handle latency samples, percentiles, JSON report |
| `ConnectionManagerService` | Client sessions + message handler callback |
| `SocketServerService` | Non-blocking TCP accept/read loop via `poll` |

Entry point: `src/server.cpp`

## Project layout

```text
SocketServer/
├── CMakeLists.txt
├── README.md
├── scripts/
│   └── bench_latency.py   # localhost RTT / load driver
├── include/
│   ├── core/              # Singleton, IService, ServiceLocator
│   └── services/          # Logger, Config, Latency, ConnectionManager, SocketServer
└── src/
    ├── server.cpp
    └── services/
        └── SocketServerService.cpp
```
