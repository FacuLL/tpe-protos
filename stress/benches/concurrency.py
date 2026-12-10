"""
N clientes hacen el handshake SOCKS completo a la vez (hello, auth, CONNECT).
Recién cuando todos lo intentaron, cada uno baja 64 KiB: así las N conexiones
están abiertas al mismo tiempo. Exitosos = handshake y descarga completos.
El handshake incluye lo que tarda el script en arrancar N hilos a la vez.
"""
from common import download, ms, parallel, percentile, timed

TITLE = "Conexiones simultáneas"
COLUMNS = ["Clientes", "Exitosos", "Handshake p50 (ms)", "Handshake p99 (ms)", "Tiempo total (s)"]

COUNTS = [100, 250, 500]
NBYTES = 64 << 10


def run(env):
    for n in COUNTS:
        def connect(_):
            return timed(env.socks)

        opened, elapsed = timed(parallel, range(n), connect)
        ok = [r for r in opened if not isinstance(r, Exception)]
        downloads, t = timed(parallel, [s for s, _ in ok], lambda s: download(s, NBYTES))
        for s, _ in ok:
            s.close()
        handshakes = [secs for _, secs in ok]
        good = sum(not isinstance(r, Exception) for r in downloads)
        yield [n, good, ms(percentile(handshakes, .5)), ms(percentile(handshakes, .99)), f"{elapsed + t:.2f}"]
