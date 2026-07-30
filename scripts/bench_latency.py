#!/usr/bin/env python3
"""Local echo latency driver for SocketServer."""

import socket
import sys
import time


def main() -> int:
    host = "127.0.0.1"
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 19090
    n = int(sys.argv[2]) if len(sys.argv) > 2 else 2000
    payload = b"latency-probe\n"

    # Warm connection: discard welcome banner
    with socket.create_connection((host, port), timeout=2) as s:
        s.settimeout(2)
        # Read welcome
        _ = s.recv(256)
        rtts = []
        for i in range(n):
            t0 = time.perf_counter()
            s.sendall(payload)
            data = b""
            while b"\n" not in data:
                chunk = s.recv(256)
                if not chunk:
                    raise RuntimeError("server closed")
                data += chunk
            t1 = time.perf_counter()
            rtts.append((t1 - t0) * 1e6)
            if data.strip() != payload.strip():
                # still count; echo may include extra
                pass

    rtts.sort()
    def pct(p: float) -> float:
        if not rtts:
            return 0.0
        idx = p * (len(rtts) - 1)
        lo = int(idx)
        hi = min(lo + 1, len(rtts) - 1)
        w = idx - lo
        return rtts[lo] * (1 - w) + rtts[hi] * w

    print(f"client_rtt_samples={len(rtts)}")
    print(f"client_rtt_min_us={rtts[0]:.2f}")
    print(f"client_rtt_p50_us={pct(0.50):.2f}")
    print(f"client_rtt_p90_us={pct(0.90):.2f}")
    print(f"client_rtt_p99_us={pct(0.99):.2f}")
    print(f"client_rtt_max_us={rtts[-1]:.2f}")
    print(f"client_rtt_mean_us={sum(rtts)/len(rtts):.2f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
