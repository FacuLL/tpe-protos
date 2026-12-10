#!/usr/bin/env python3
"""
run.py - suite de stress de socks5d. Imprime una tabla markdown por bench.

  python3 stress/run.py                 todos los benches
  python3 stress/run.py throughput dns  solo esos
  python3 stress/run.py --list          lista los benches

Levanta su propio socks5d (bin/socks5d, compilar antes con `make`) en
127.0.0.1:21080 y management en :28080, y un servidor de origen propio. Cada
bench está en benches/<nombre>.py; qué mide está en su docstring.
"""
import argparse
import importlib
import inspect
import os
import platform
import resource
import sys
import threading
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from common import BOBI, SOCKS5D, Env   # noqa: E402

BENCHES = ["throughput", "degradation", "concurrency", "overcap", "conn_rate", "dns", "latency", "memory"]


def system_info():
    cpu = next((line.split(":", 1)[1].strip() for line in open("/proc/cpuinfo") if line.startswith("model name")), "?")
    return f"{platform.system()} {platform.release()} · {cpu} · {os.cpu_count()} núcleos · Python {platform.python_version()}"


def print_row(cells):
    print("| " + " | ".join(map(str, cells)) + " |", flush=True)


def run_bench(env, name):
    bench = importlib.import_module(f"benches.{name}")
    print(f"## {bench.TITLE}\n\n{inspect.cleandoc(bench.__doc__)}\n")
    print_row(bench.COLUMNS)
    print_row(["---"] * len(bench.COLUMNS))
    for row in bench.run(env):   # cada fila se imprime apenas se mide
        print_row(row)
    print()


def main():
    ap = argparse.ArgumentParser(description="suite de stress de socks5d")
    ap.add_argument("benches", nargs="*", metavar="bench", help=f"default: todos ({', '.join(BENCHES)})")
    ap.add_argument("--list", action="store_true", help="lista los benches y termina")
    args = ap.parse_args()

    if args.list:
        for name in BENCHES:
            print(f"{name:12} {importlib.import_module(f'benches.{name}').TITLE}")
        return 0
    unknown = set(args.benches) - set(BENCHES)
    if unknown:
        ap.error(f"bench desconocido: {', '.join(sorted(unknown))}")
    if not SOCKS5D.exists() or not BOBI.exists():
        sys.exit("falta bin/socks5d o bin/bobi: compilar con `make`")

    # 500 clientes + sus hilos: subir el límite de fds de este proceso al máximo
    _, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
    resource.setrlimit(resource.RLIMIT_NOFILE, (hard, hard))
    threading.stack_size(256 << 10)

    print(f"# socks5d: pruebas de stress\n\n{system_info()}\n")
    with Env() as env:
        for name in args.benches or BENCHES:
            run_bench(env, name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
