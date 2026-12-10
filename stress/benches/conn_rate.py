"""
Conexiones cortas durante 2 s: handshake, bajar 1 KiB y cerrar, repetido por
K clientes en paralelo (un proceso cada uno). Mide el costo de accept +
handshake + conexión al origen. "Directo" es el mismo ciclo sin proxy: si
el proxy se le acerca, el límite es el script y no socks5d.
"""
from common import CpuMeter, abort, download, ms, percentile, rate_loop

TITLE = "Tasa de conexiones cortas"
COLUMNS = ["Clientes", "Directo (con/s)", "Proxy (con/s)", "Latencia p50 (ms)", "Latencia p99 (ms)",
           "Errores", "CPU socks5d"]

WORKERS = [1, 8, 32]
SECONDS = 2
NBYTES = 1 << 10


def cycle(open_conn):
    def op():
        s = open_conn()
        download(s, NBYTES)
        abort(s)
    return op


def run(env):
    for k in WORKERS:
        direct, _, _ = rate_loop(k, SECONDS, cycle(env.direct))
        cpu = CpuMeter(env)
        rate, lat, errors = rate_loop(k, SECONDS, cycle(env.socks))
        yield [k, f"{direct:.0f}", f"{rate:.0f}", ms(percentile(lat, .5)), ms(percentile(lat, .99)), errors, cpu]
