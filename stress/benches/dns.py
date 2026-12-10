"""
El mismo ciclo que "tasa de conexiones" (8 procesos, 2 s), pidiendo el CONNECT
por IP o por nombre. Con nombre, socks5d resuelve con getaddrinfo en un hilo
aparte; `localhost` sale de /etc/hosts, así que se mide el costo del hilo y no
el de un servidor DNS.
"""
from common import CpuMeter, abort, download, ms, percentile, rate_loop

TITLE = "Resolución de nombres"
COLUMNS = ["Destino", "Conexiones/s", "Latencia p50 (ms)", "Latencia p99 (ms)", "Errores", "CPU socks5d"]

WORKERS = 8
SECONDS = 2
TARGETS = ["127.0.0.1", "localhost"]


def run(env):
    for host in TARGETS:
        def op():
            s = env.socks(host)
            download(s, 1 << 10)
            abort(s)

        cpu = CpuMeter(env)
        rate, lat, errors = rate_loop(WORKERS, SECONDS, op)
        yield [host, f"{rate:.0f}", ms(percentile(lat, .5)), ms(percentile(lat, .99)), errors, cpu]
