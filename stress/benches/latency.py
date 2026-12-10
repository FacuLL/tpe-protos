"""
Latencia mientras N descargas sin fin saturan el proxy: 50 handshakes SOCKS
nuevos (uno tras otro) y 10 `bobi metrics`. bobi es un proceso nuevo cada vez:
la fila sin carga muestra cuánto es arranque del proceso. Si el selector es
justo, la latencia sube poco aunque el proxy esté al 100% de CPU.
"""
from common import Bulk, ms, percentile, timed

TITLE = "Latencia bajo carga"
COLUMNS = ["Descargas de fondo", "Handshake p50 / p99 (ms)", "bobi metrics p50 / p99 (ms)", "Fondo (MB/s)"]

BACKGROUND = [0, 16, 64]


def run(env):
    for _ in range(5):   # precalentar: el primer handshake y el primer bobi tardan más
        env.socks().close()
    env.bobi("metrics")
    for n in BACKGROUND:
        with Bulk(env, n) as bulk:
            handshakes = []
            for _ in range(50):
                s, secs = timed(env.socks)
                s.close()
                handshakes.append(secs)
            bobi = [timed(env.bobi, "metrics")[1] for _ in range(10)]
        both = lambda xs: f"{ms(percentile(xs, .5))} / {ms(percentile(xs, .99))}"
        yield [n, both(handshakes), both(bobi), f"{bulk.mbps:.0f}" if n else "-"]
