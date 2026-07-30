# SocketServer

C++20 TCP socket server built with Meyer’s singletons and a service locator.

## Requirements

- CMake ≥ 3.20
- C++20 compiler (Apple Clang 16+ / GCC 11+ / Clang 14+)
- POSIX sockets (`poll`, non-blocking I/O)
- Python 3 (optional, for the text-echo latency driver)

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Binaries:

| Binary | Source | Role |
|--------|--------|------|
| `build/socket_server` | `src/server.cpp` | TCP server |
| `build/socket_client` | `src/client.cpp` | ProcessOrder RTT bench client |

## Run

```bash
./build/socket_server \
  [--host 0.0.0.0] [--port 8080] [--backlog 128] [--max-clients 1024] \
  [--order-capacity 131072] [--latency-capacity 131072] [--no-store-orders]
```

| Flag | Default | Description |
|------|---------|-------------|
| `--host` | `0.0.0.0` | Bind address |
| `--port` | `8080` | Listen port |
| `--backlog` | `128` | `listen()` backlog |
| `--max-clients` | `1024` | Max concurrent clients |
| `--order-capacity` | `131072` | Pre-reserve `OrderService` map buckets (avoids rehash spikes) |
| `--latency-capacity` | `131072` | Pre-reserve latency sample vector (avoids realloc spikes) |
| `--store-orders` | `true` | `true`/`false` — store accepted orders by id |
| `--no-store-orders` | | Accept/reject without storing (hot-path bench mode) |
| `-h` / `--help` | | Show usage |

Stop with `Ctrl+C` (SIGINT / SIGTERM).

On shutdown the server prints order counters, latency percentiles, and writes `latency_report.json`.

## Test client (text echo)

```bash
printf 'hello\n' | nc 127.0.0.1 8080
```

Expected:

```text
WELCOME SocketServer C++20
hello
```

Non-order payloads are echoed back unchanged.

## ProcessOrder (256 bytes)

Binary frames with magic **`ORD1`** (`0x3144524F`) and exact size **256** are handled by `OrderService`. The server replies with the same 256-byte struct and an updated `status`:

| Status | Value |
|--------|-------|
| New | 0 |
| Accepted | 1 |
| Rejected | 2 |
| Filled | 3 |

Packed layout (`#pragma pack(1)`):

| Offset | Field | Size |
|--------|-------|------|
| 0 | `magic` | 4 |
| 4 | `version` / `flags` | 2 + 2 |
| 8 | `order_id` | 8 |
| 16 | `client_id` | 8 |
| 24 | `timestamp_ns` | 8 |
| 32 | `symbol` | 16 |
| 48 | `side` / `type` / `status` / `reserved0` | 1×4 |
| 52 | `quantity` | 8 |
| 60 | `price` | 8 |
| 68 | `account` | 32 |
| 100 | `note` | 64 |
| 164 | `reserved` | 92 |

Accept rules: non-empty symbol, `order_id != 0`, `quantity > 0`, valid side; limit orders also require `price > 0`.

## Latency report

`LatencyService` records **internal handle latency**: after `recv()` returns through message dispatch / order process and `send_all()` complete.

Sample capacity is pre-reserved (`--latency-capacity`). Once full, further samples are dropped so the hot path never reallocates.

On shutdown:

```text
orders accepted=100000 rejected=0 stored=100000
latency samples=100000 min=1.12us p50=1.67us p90=2.12us p99=4.83us max=199.29us mean=1.81us
wrote latency_report.json (100000 samples)
```

## Benchmark with `client.cpp`

```bash
# terminal 1
./build/socket_server --port 19202 --order-capacity 131072 --latency-capacity 131072

# terminal 2
./build/socket_client --host 127.0.0.1 --port 19202 --count 100000
```

`socket_client` options:

| Flag | Default | Description |
|------|---------|-------------|
| `--host` | `127.0.0.1` | Server host |
| `--port` | `8080` | Server port |
| `--count` | `3000` | Number of ProcessOrder frames |
| `--symbol` | `AAPL` | Order symbol |
| `--qty` | `100` | Quantity |
| `--price` | `15000000000` | Scaled price |
| `--out` | `client_latency_report.json` | Client RTT JSON report |

Client RTT = send 256B `ProcessOrder` → recv 256B reply (`TCP_NODELAY`).

### Example results (100000 orders, localhost)

With capacity pre-reserve + store enabled:

| Metric | p50 | p99 | mean | max |
|--------|-----|-----|------|-----|
| client.cpp RTT (µs) | 12.88 | 25.42 | 13.33 | 1039.88 |
| Server internal (µs) | 1.67 | 4.83 | 1.81 | 199.29 |

Hot-path only (`--no-store-orders`):

| Metric | p50 | p99 | mean | max |
|--------|-----|-----|------|-----|
| client.cpp RTT (µs) | 12.67 | 23.92 | 13.11 | 653.50 |
| Server internal (µs) | 1.58 | 3.83 | 1.71 | 69.17 |

### Why max used to spike (and how it was fixed)

Without pre-sizing, a 100k run could show **~5 ms max** on both client RTT and server internal latency (nearly identical), because the spike sat inside `OrderService` / `LatencyService` on the server:

1. `unordered_map` **rehash** while storing orders  
2. `vector` **realloc** while recording latency samples  
3. residual OS scheduling (still explains occasional sub‑ms / low‑ms client outliers)

Mitigations:

- `--order-capacity` / `--latency-capacity` — allocate up front  
- `--no-store-orders` — skip map inserts on the hot path  
- keep per-order logs at debug (not info) during load

### Python driver (optional text echo)

```bash
python3 scripts/bench_latency.py 19090 3000
```

## Architecture

| Component | Role |
|-----------|------|
| `Singleton<T>` | Thread-safe Meyer singleton + `SingletonLike` concept |
| `IService` | `init` / `shutdown` / `is_running` contract |
| `ServiceLocator` | Registers services; init in order, shutdown reverse |
| `LoggerService` | Thread-safe `std::format` logging |
| `ConfigService` | Host/port/capacities + CLI parsing |
| `LatencyService` | Internal handle latency samples, percentiles, JSON report |
| `OrderService` | Process 256-byte `ProcessOrder` frames (accept/reject/store) |
| `ConnectionManagerService` | Client sessions + message handler callback |
| `SocketServerService` | Non-blocking TCP accept/read loop via `poll` |

Entry points: `src/server.cpp`, `src/client.cpp`

## Project layout

```text
SocketServer/
├── CMakeLists.txt
├── README.md
├── scripts/
│   └── bench_latency.py      # text-echo RTT driver
├── include/
│   ├── core/                 # Singleton, IService, ServiceLocator
│   └── services/             # Logger, Config, Latency, Order, ConnectionManager, SocketServer
└── src/
    ├── server.cpp
    ├── client.cpp            # ProcessOrder RTT latency client
    └── services/
        └── SocketServerService.cpp
```
