# SocketServer

C++20 TCP server with ProcessOrder (256B) handling and latency reporting.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

Binaries: `build/socket_server`, `build/socket_client`, `build/server_interface`

## gRPC-style interface server

Single-file service layer (`src/server_interface.cpp`):

- `rpc::Status` / `ServerContext` / `Service` / `ServerBuilder` / `Server`
- `order.OrderService`: `Process` / `Get` / `Ping`
- Internal latency: dispatch → `send_all` complete

```bash
./build/server_interface [--host 0.0.0.0] [--port 50051] \
  [--order-capacity 131072] [--no-store-orders]
```

| Flag | Default | Notes |
|------|---------|-------|
| `--host` | `0.0.0.0` | Bind address |
| `--port` | `50051` | Listen port |
| `--order-capacity` | `131072` | Pre-reserve order map |
| `--no-store-orders` | | Skip order storage |

Wire frame (`RPC1`): 14B header + payload. Methods: Process=1, Get=2, Ping=3.

Stop with `Ctrl+C`. Shutdown prints order counters + internal latency, writes `server_interface_internal_latency.json`.

### Internal latency (example, 100k Process, `--no-store-orders`)

| Metric | p50 | p99 | mean | max |
|--------|-----|-----|------|-----|
| Internal handle (µs) | 2.79 | 7.04 | 2.99 | 205.04 |

Definition: RPC method dispatch → response `send_all()` complete.

## Run `socket_server`

```bash
./build/socket_server \
  [--host 0.0.0.0] [--port 8080] [--backlog 128] [--max-clients 1024] \
  [--order-capacity 131072] [--latency-capacity 131072] [--no-store-orders]
```

| Flag | Default | Notes |
|------|---------|-------|
| `--host` | `0.0.0.0` | Bind address |
| `--port` | `8080` | Listen port |
| `--backlog` | `128` | `listen()` backlog |
| `--max-clients` | `1024` | Max concurrent clients |
| `--order-capacity` | `131072` | Pre-reserve order map buckets |
| `--latency-capacity` | `131072` | Pre-reserve latency sample vector |
| `--store-orders` | `true` | `true`/`false` — persist accepted orders |
| `--no-store-orders` | | Skip storage (bench hot path) |

Stop with `Ctrl+C`. Shutdown prints order stats, latency percentiles, and writes `latency_report.json`.

## Text echo

```bash
printf 'hello\n' | nc 127.0.0.1 8080
```

Non-256B payloads are echoed unchanged.

## ProcessOrder (256 bytes)

Binary frames: magic **`ORD1`** (`0x3144524F`), exact size **256**.

| Status | Value |
|--------|-------|
| New | 0 |
| Accepted | 1 |
| Rejected | 2 |
| Filled | 3 |

Accept rules: non-empty symbol, `order_id != 0`, `quantity > 0`, valid side; limit orders need `price > 0`.

## Benchmark `socket_client`

```bash
# terminal 1
./build/socket_server --port 19202 --order-capacity 131072 --latency-capacity 131072

# terminal 2
./build/socket_client --host 127.0.0.1 --port 19202 --count 100000
```

| Flag | Default | Notes |
|------|---------|-------|
| `--host` | `127.0.0.1` | Server host |
| `--port` | `8080` | Server port |
| `--count` | `3000` | ProcessOrder frames to send |
| `--symbol` | `AAPL` | Order symbol |
| `--qty` | `100` | Quantity |
| `--price` | `15000000000` | Scaled price |
| `--out` | `client_latency_report.json` | RTT JSON report |

Client RTT = send 256B → recv 256B reply (`TCP_NODELAY`).
