"""
N conexiones bajan en paralelo 2 GiB en total (2 GiB / N cada una), con el
buffer por defecto. Se abren todas antes de empezar a transferir. "Total" es
lo transferido sobre el tiempo hasta que termina la última; "por conexión"
muestra cómo se reparte entre ellas.
"""
from common import CpuMeter, download, mbps, median, parallel, timed

TITLE = "Degradación del throughput con conexiones en paralelo"
COLUMNS = ["Conexiones", "Directo total (MB/s)", "Proxy total (MB/s)",
           "Por conexión mín / mediana / máx (MB/s)", "Errores", "CPU socks5d"]

TOTAL = 2 << 30
COUNTS = [1, 4, 16, 64, 256, 500]


def transfer(open_conn, n):
    """(MB/s total, MB/s de cada conexión, errores)"""
    nbytes = TOTAL // n
    socks = [s for s in parallel(range(n), lambda _: open_conn()) if not isinstance(s, Exception)]
    results, elapsed = timed(parallel, socks, lambda s: timed(download, s, nbytes)[1])
    for s in socks:
        s.close()
    secs = [r for r in results if not isinstance(r, Exception)]
    per_conn = [nbytes / t / 1e6 for t in secs]
    return mbps(nbytes * len(secs), elapsed), per_conn, n - len(secs)


def run(env):
    for n in COUNTS:
        direct, _, _ = transfer(env.direct, n)
        cpu = CpuMeter(env)
        total, per_conn, errors = transfer(env.socks, n)
        spread = f"{min(per_conn):.0f} / {median(per_conn):.0f} / {max(per_conn):.0f}" if per_conn else "-"
        yield [n, direct, total, spread, errors, cpu]
