"""
Una sola conexión: baja y después sube 2 GiB, con cada tamaño de buffer de E/S
(`bobi set buffer`). La fila "directo" es el techo de la medición: lo mismo
sin pasar por el proxy.
"""
from common import DEFAULT_BUFFER, CpuMeter, download, mbps, size, timed, upload

TITLE = "Throughput de una conexión"
COLUMNS = ["Buffer", "Bajada (MB/s)", "Subida (MB/s)", "CPU socks5d"]

NBYTES = 2 << 30
BUFFERS = [4 << 10, 16 << 10, 64 << 10, 256 << 10, 1 << 20]


def transfer(sock):
    with sock:
        _, down = timed(download, sock, NBYTES)
        _, up = timed(upload, sock, NBYTES)
    return mbps(NBYTES, down), mbps(NBYTES, up)


def run(env):
    yield ["directo", *transfer(env.direct()), "-"]
    for buf in BUFFERS:
        env.set_buffer(buf)
        cpu = CpuMeter(env)
        yield [size(buf), *transfer(env.socks()), cpu]
    env.set_buffer(DEFAULT_BUFFER)
