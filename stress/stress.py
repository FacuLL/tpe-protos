#!/usr/bin/env python3
"""
stress.py - prueba de carga del proxy SOCKSv5 (solo biblioteca estándar).

Levanta un servidor destino propio en 127.0.0.1 (descarta lo que recibe y
responde con `--size' bytes), y abre `-n' clientes SOCKS concurrentes que:
  hello (user/pass) -> auth -> CONNECT al destino -> envían y reciben datos
y se mantienen abiertos hasta que todos terminan el handshake, para medir
conexiones *simultáneas* y no solo seguidas.

Uso:
  ./socks5d -u juan:1234 &
  python3 stress/stress.py -n 500 -u juan -p 1234 --size 1048576

Requiere `ulimit -n' mayor a 2*n (este proceso abre 2 fds por cliente).
"""
import argparse
import asyncio
import struct
import time


async def target_server(size):
    """destino: lee 1 byte (el "pedido") y responde con `size' bytes"""
    chunk = b"x" * 65536

    async def handle(reader, writer):
        try:
            await reader.readexactly(1)
            left = size
            while left > 0:
                writer.write(chunk[:min(left, len(chunk))])
                left -= min(left, len(chunk))
                await writer.drain()
        except (ConnectionError, asyncio.IncompleteReadError):
            pass
        finally:
            writer.close()

    server = await asyncio.start_server(handle, "127.0.0.1", 0, backlog=4096)
    return server, server.sockets[0].getsockname()[1]


async def socks_client(args, target_port, all_connected, stats):
    t0 = time.monotonic()
    try:
        r, w = await asyncio.open_connection(args.host, args.port)
        # hello: VER=5, 1 método, USERPASS (o NO_AUTH si no hay usuario)
        method = 0x02 if args.user else 0x00
        w.write(bytes([5, 1, method]))
        ver, chosen = await r.readexactly(2)
        if chosen != method:
            raise RuntimeError(f"method rejected ({chosen:#x})")
        if args.user:
            u, p = args.user.encode(), args.password.encode()
            w.write(bytes([1, len(u)]) + u + bytes([len(p)]) + p)
            _, status = await r.readexactly(2)
            if status != 0:
                raise RuntimeError("auth failed")
        # CONNECT 127.0.0.1:target_port
        w.write(bytes([5, 1, 0, 1, 127, 0, 0, 1]) + struct.pack("!H", target_port))
        ver, rep, _, atyp = await r.readexactly(4)
        await r.readexactly({1: 4, 4: 16}.get(atyp, 0) + 2)
        if rep != 0:
            raise RuntimeError(f"REP {rep:#04x}")
        stats["handshake"].append(time.monotonic() - t0)

        # esperar a que TODOS estén conectados: así medimos simultáneas
        stats["connected"] += 1
        if stats["connected"] == args.n:
            all_connected.set()
        await all_connected.wait()

        t1 = time.monotonic()
        w.write(b"g")
        got = 0
        while got < args.size:
            data = await r.read(65536)
            if not data:
                break
            got += len(data)
        stats["bytes"] += got
        stats["transfer"].append(time.monotonic() - t1)
        if got != args.size:
            raise RuntimeError(f"short read {got}/{args.size}")
        stats["ok"] += 1
        w.close()
    except Exception as e:  # noqa: BLE001 - queremos contar cualquier fallo
        key = f"{type(e).__name__}: {str(e)[:60]}"
        stats["errors"][key] = stats["errors"].get(key, 0) + 1
        # un fallo no debe dejar colgados a los que esperan al resto
        stats["connected"] += 1
        if stats["connected"] == args.n:
            all_connected.set()


async def main():
    ap = argparse.ArgumentParser(description="stress test del proxy SOCKSv5")
    ap.add_argument("-n", type=int, default=500, help="clientes concurrentes")
    ap.add_argument("--host", default="127.0.0.1", help="dirección del proxy")
    ap.add_argument("--port", type=int, default=1080, help="puerto del proxy")
    ap.add_argument("-u", "--user", default=None, help="usuario (sin -u: NO_AUTH)")
    ap.add_argument("-p", "--password", default="", help="contraseña")
    ap.add_argument("--size", type=int, default=1 << 20, help="bytes que baja cada cliente")
    ap.add_argument("--timeout", type=float, default=60, help="segundos máximos")
    args = ap.parse_args()

    server, target_port = await target_server(args.size)
    stats = {"ok": 0, "connected": 0, "bytes": 0, "handshake": [], "transfer": [], "errors": {}}
    all_connected = asyncio.Event()

    t0 = time.monotonic()
    tasks = [socks_client(args, target_port, all_connected, stats) for _ in range(args.n)]
    try:
        await asyncio.wait_for(asyncio.gather(*tasks), args.timeout)
    except asyncio.TimeoutError:
        stats["errors"]["timeout global"] = 1
    elapsed = time.monotonic() - t0
    server.close()

    def pct(xs, q):
        return sorted(xs)[int(q * (len(xs) - 1))] * 1000 if xs else float("nan")

    print(f"clientes:        {args.n}")
    print(f"exitosos:        {stats['ok']}")
    print(f"tiempo total:    {elapsed:.2f} s")
    print(f"handshake p50:   {pct(stats['handshake'], .5):.1f} ms   p99: {pct(stats['handshake'], .99):.1f} ms")
    print(f"throughput:      {stats['bytes'] / elapsed / 1e6:.2f} MB/s agregado")
    for err, count in sorted(stats["errors"].items(), key=lambda kv: -kv[1]):
        print(f"error x{count}:  {err}")


if __name__ == "__main__":
    asyncio.run(main())
