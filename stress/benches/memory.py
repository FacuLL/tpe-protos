"""
RSS de socks5d (VmRSS) con 500 conexiones, por tamaño de buffer, cada fila con
un socks5d nuevo. "Inactivas": handshake hecho, sin tráfico. "Tras transferir":
cada una bajó y subió 1 MiB y sigue abierta. "Teórico" = 500 x 2 buffers.
El kernel asigna las páginas de un buffer recién cuando se escriben: por eso
las conexiones inactivas ocupan mucho menos que el teórico.
"""
from common import download, failed, parallel, size, upload

TITLE = "Memoria"
COLUMNS = ["Buffer", "Teórico (MiB)", "Sin conexiones (MiB)", "Inactivas (MiB)", "Tras transferir (MiB)", "Errores"]

N = 500
BUFFERS = [4 << 10, 64 << 10, 256 << 10]
NBYTES = 1 << 20


def run(env):
    for buf in BUFFERS:
        env.restart()
        env.set_buffer(buf)
        base = env.rss_mib()
        opened = parallel(range(N), lambda _: env.socks())
        socks = [s for s in opened if not isinstance(s, Exception)]
        idle = env.rss_mib()
        moved = parallel(socks, lambda s: (download(s, NBYTES), upload(s, NBYTES)))
        active = env.rss_mib()
        for s in socks:
            s.close()
        yield [size(buf), f"{N * 2 * buf / (1 << 20):.0f}", f"{base:.1f}", f"{idle:.1f}", f"{active:.1f}",
               failed(opened) + failed(moved)]
    env.restart()
