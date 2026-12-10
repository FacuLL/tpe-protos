"""
socks5d con `ulimit -n 64`: el tope queda en (64 - 16) / 2 = 24 conexiones.
40 clientes mandan el saludo SOCKS; los que pasan el tope esperan en el
backlog de listen() (sin respuesta, sin gastar CPU) y entran a medida que se
cierran conexiones.
"""
import select
import socket
import time

from common import PROXY_PORT, CpuMeter

TITLE = "Por encima del tope de conexiones"
COLUMNS = ["Paso", "Atendidos", "En el backlog", "CPU socks5d"]

NOFILE = 64
CLIENTS = 40


def answered(waiting, secs):
    """los de `waiting' que reciben la respuesta al saludo en `secs' (los saca de la lista)"""
    got, deadline = [], time.monotonic() + secs
    while waiting and time.monotonic() < deadline:
        ready, _, _ = select.select(waiting, [], [], max(0, deadline - time.monotonic()))
        for s in ready:
            if s.recv(2) == b"\x05\x02":
                got.append(s)
            waiting.remove(s)
    return got


def run(env):
    env.restart(nofile=NOFILE)
    try:
        waiting = []
        for _ in range(CLIENTS):
            s = socket.create_connection(("127.0.0.1", PROXY_PORT))
            s.sendall(b"\x05\x01\x02")
            waiting.append(s)

        cpu = CpuMeter(env)
        served = answered(waiting, 1.5)
        yield [f"{CLIENTS} clientes mandan el saludo", len(served), len(waiting), cpu]

        for s in served[:4]:
            s.close()
        cpu = CpuMeter(env)
        more = answered(waiting, 1.5)
        yield ["se cierran 4 atendidos", len(more), len(waiting), cpu]

        for s in served[4:] + more:
            s.close()
        cpu = CpuMeter(env)
        rest = answered(waiting, 1.5)
        yield ["se cierran todos", len(rest), len(waiting), cpu]
        for s in rest + waiting:
            s.close()
    finally:
        env.restart()
