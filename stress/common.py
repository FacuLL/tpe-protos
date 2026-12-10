"""
common.py - piezas que comparten los benches.
"""
import multiprocessing
import os
import resource
import signal
import socket
import statistics
import struct
import subprocess
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOCKS5D = ROOT / "bin" / "socks5d"
BOBI = ROOT / "bin" / "bobi"

PROXY_PORT = 21080
MGMT_PORT = 28080
USER, PASSWORD = "bench", "bench"
ADMIN = "admin:admin"
DEFAULT_BUFFER = 4096   # CONFIG_DEFAULT_IO_BUFFER_SIZE
DEFAULT_NOFILE = 1024   # FD_SETSIZE: con esto el tope de socks5d es 504 conexiones
TIMEOUT = 15            # segundos máximos de cualquier operación de socket

CHUNK = memoryview(bytes(1 << 20))
_local = threading.local()


def _recv_buffer():
    """buffer de recepción por hilo (256 KiB): 500 hilos no ocupan 500 MiB"""
    if not hasattr(_local, "buf"):
        _local.buf = memoryview(bytearray(256 << 10))
    return _local.buf


# --- E/S --------------------------------------------------------------------

def send_n(sock, n):
    while n > 0:
        k = min(n, len(CHUNK))
        sock.sendall(CHUNK[:k])
        n -= k


def recv_n(sock, n):
    buf = _recv_buffer()
    while n > 0:
        k = sock.recv_into(buf, min(n, len(buf)))
        if k == 0:
            raise ConnectionError(f"EOF con {n} bytes pendientes")
        n -= k


def recv_exact(sock, n):
    data = b""
    while len(data) < n:
        chunk = sock.recv(n - len(data))
        if not chunk:
            raise ConnectionError("EOF")
        data += chunk
    return data


def download(sock, n):
    sock.sendall(b"D" + n.to_bytes(8, "big"))
    recv_n(sock, n)


def upload(sock, n):
    sock.sendall(b"U" + n.to_bytes(8, "big"))
    send_n(sock, n)
    recv_exact(sock, 1)


def abort(sock):
    """cierra con RST: no deja TIME_WAIT (los benches de tasa abren miles)"""
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    sock.close()


# --- origen -----------------------------------------------------------------

def _origin_serve(conn):
    with conn:
        try:
            while True:
                header = conn.recv(9, socket.MSG_WAITALL)
                if len(header) < 9:
                    return
                op, n = header[0], int.from_bytes(header[1:], "big")
                if op == ord("D"):
                    send_n(conn, n)
                elif op == ord("U"):
                    recv_n(conn, n)
                    conn.sendall(b"k")
                else:
                    return
        except OSError:
            pass   # el cliente cortó (Bulk, abort)


def _origin_main(listener):
    threading.stack_size(256 << 10)
    while True:
        conn, _ = listener.accept()
        threading.Thread(target=_origin_serve, args=(conn,), daemon=True).start()


def _start_origin():
    """en otro proceso para no competir por el GIL con los clientes"""
    listener = socket.socket(socket.AF_INET6)   # [::] acepta IPv4 e IPv6 (bench dns: localhost)
    listener.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("::", 0))
    listener.listen(4096)
    proc = multiprocessing.get_context("fork").Process(target=_origin_main, args=(listener,), daemon=True)
    proc.start()
    port = listener.getsockname()[1]
    listener.close()
    return proc, port


# --- entorno ----------------------------------------------------------------

class Env:
    def __init__(self):
        self.origin, self.origin_port = _start_origin()
        self.proxy = None
        self.restart()

    def restart(self, nofile=DEFAULT_NOFILE):
        """socks5d nuevo (memoria y métricas desde cero) con `nofile' fds"""
        self.stop_proxy()

        def limit_fds():
            resource.setrlimit(resource.RLIMIT_NOFILE, (nofile, resource.getrlimit(resource.RLIMIT_NOFILE)[1]))

        self.proxy = subprocess.Popen(
            [SOCKS5D, "-l", "127.0.0.1", "-p", str(PROXY_PORT), "-L", "127.0.0.1", "-P", str(MGMT_PORT),
             "-u", f"{USER}:{PASSWORD}", "-a", ADMIN],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, preexec_fn=limit_fds)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", MGMT_PORT), timeout=1).close()
                return
            except OSError:
                time.sleep(0.02)
        raise RuntimeError("socks5d no arrancó")

    def stop_proxy(self):
        if self.proxy is not None:
            self.proxy.send_signal(signal.SIGINT)
            self.proxy.send_signal(signal.SIGINT)   # la segunda no espera conexiones abiertas
            self.proxy.wait(10)
            self.proxy = None

    def close(self):
        self.stop_proxy()
        self.origin.kill()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    # conexiones al origen
    def direct(self):
        return socket.create_connection(("127.0.0.1", self.origin_port), timeout=TIMEOUT)

    def socks(self, host="127.0.0.1"):
        """handshake completo: hello (user/pass), auth, CONNECT a host:origen"""
        s = socket.create_connection(("127.0.0.1", PROXY_PORT), timeout=TIMEOUT)
        try:
            s.sendall(b"\x05\x01\x02")
            if recv_exact(s, 2) != b"\x05\x02":
                raise ConnectionError("método rechazado")
            u, p = USER.encode(), PASSWORD.encode()
            s.sendall(bytes([1, len(u)]) + u + bytes([len(p)]) + p)
            if recv_exact(s, 2)[1] != 0:
                raise ConnectionError("autenticación rechazada")
            try:
                addr = b"\x01" + socket.inet_aton(host)
            except OSError:
                addr = b"\x03" + bytes([len(host)]) + host.encode()
            s.sendall(b"\x05\x01\x00" + addr + self.origin_port.to_bytes(2, "big"))
            _, rep, _, atyp = recv_exact(s, 4)
            recv_exact(s, {1: 4, 4: 16}[atyp] + 2)
            if rep != 0:
                raise ConnectionError(f"REP {rep:#04x}")
            return s
        except BaseException:
            s.close()
            raise

    # management y medición del proceso
    def bobi(self, *args):
        subprocess.run([BOBI, "-L", "127.0.0.1", "-P", str(MGMT_PORT), "-a", ADMIN, *map(str, args)],
                       check=True, stdout=subprocess.DEVNULL, timeout=TIMEOUT)

    def set_buffer(self, size):
        self.bobi("set", "buffer", size)

    def cpu_seconds(self):
        fields = Path(f"/proc/{self.proxy.pid}/stat").read_text().rsplit(")", 1)[1].split()
        return (int(fields[11]) + int(fields[12])) / os.sysconf("SC_CLK_TCK")   # utime + stime

    def rss_mib(self):
        for line in Path(f"/proc/{self.proxy.pid}/status").read_text().splitlines():
            if line.startswith("VmRSS:"):
                return int(line.split()[1]) / 1024
        raise RuntimeError("sin VmRSS")


# --- medición ---------------------------------------------------------------

def timed(fn, *args):
    """(resultado, segundos)"""
    t0 = time.perf_counter()
    result = fn(*args)
    return result, time.perf_counter() - t0


def percentile(xs, q):
    xs = sorted(xs)
    return xs[round(q * (len(xs) - 1))] if xs else float("nan")


def median(xs):
    return statistics.median(xs) if xs else float("nan")


def parallel(items, fn):
    """fn(item) para cada item, todos a la vez (un hilo cada uno). Devuelve los
    resultados en orden; si alguno falla, su resultado es la excepción."""
    def guarded(item):
        try:
            return fn(item)
        except Exception as e:   # noqa: BLE001 - el bench cuenta los fallos
            return e
    items = list(items)
    if not items:
        return []
    with ThreadPoolExecutor(max_workers=len(items)) as pool:
        return list(pool.map(guarded, items))


def failed(results):
    return sum(isinstance(r, Exception) for r in results)


def spawn(n, fn):
    """fn(i) en `n' procesos (fork) que arrancan ya. Devuelve una función que
    espera a que terminen y da los resultados en orden (la excepción, si uno
    falló). Procesos y no hilos: con hilos, el GIL de este proceso sería el
    cuello de botella en vez del proxy."""
    ctx = multiprocessing.get_context("fork")
    results = ctx.Queue()

    def child(i):
        try:
            results.put((i, fn(i)))
        except Exception as e:   # noqa: BLE001
            results.put((i, e))

    procs = [ctx.Process(target=child, args=(i,)) for i in range(n)]
    for p in procs:
        p.start()

    def collect():
        by_index = dict(results.get() for _ in procs)
        for p in procs:
            p.join()
        return [by_index[i] for i in range(n)]
    return collect


def in_processes(n, fn):
    return spawn(n, fn)()


def rate_loop(workers, seconds, op):
    """`workers' procesos repiten op() durante `seconds'. Devuelve (ops/s, latencias, errores)"""
    def worker(_):
        lat, errors = [], 0
        deadline = time.perf_counter() + seconds
        while time.perf_counter() < deadline:
            try:
                lat.append(timed(op)[1])
            except Exception:   # noqa: BLE001
                errors += 1
        return lat, errors

    results = in_processes(workers, worker)
    lat = [x for r in results for x in r[0]]
    return len(lat) / seconds, lat, sum(r[1] for r in results)


class Bulk:
    """`n' descargas sin fin por el proxy, de fondo (un proceso cada una),
    mientras dura el with. Al salir, `mbps' es el throughput que sumaron."""

    def __init__(self, env, n):
        self.env, self.n = env, n

    def _download(self, _):
        s = self.env.socks()
        s.sendall(b"D" + (1 << 62).to_bytes(8, "big"))
        buf, got = _recv_buffer(), 0
        while not self.stop.is_set():
            got += s.recv_into(buf)
        abort(s)
        return got

    def __enter__(self):
        self.stop = multiprocessing.get_context("fork").Event()
        self.t0 = time.perf_counter()
        self.collect = spawn(self.n, self._download)
        time.sleep(0.5)   # que arranquen todas antes de medir
        return self

    def __exit__(self, *exc):
        self.stop.set()
        got = self.collect()
        elapsed = time.perf_counter() - self.t0
        errors = [r for r in got if isinstance(r, Exception)]
        if errors:
            raise errors[0]
        self.mbps = sum(got) / elapsed / 1e6


class CpuMeter:
    """CPU de socks5d entre la creación y str(): 100% = un núcleo entero"""

    def __init__(self, env):
        self.env = env
        self.cpu0, self.t0 = env.cpu_seconds(), time.perf_counter()

    def __str__(self):
        pct = (self.env.cpu_seconds() - self.cpu0) / (time.perf_counter() - self.t0) * 100
        return f"{pct:.0f}%"


# --- formato ----------------------------------------------------------------

def mbps(nbytes, secs):
    return f"{nbytes / secs / 1e6:.0f}"


def ms(secs):
    return f"{secs * 1000:.2f}"


def size(n):
    return f"{n >> 20} MiB" if n >= 1 << 20 else f"{n >> 10} KiB"
