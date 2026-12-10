# Pruebas de stress

Suite que mide throughput, concurrencia, latencia y memoria de `socks5d`.
Imprime una tabla markdown por bench, lista para pegar en el informe.

```sh
make                                  # la suite usa bin/socks5d y bin/bobi
python3 stress/run.py                 # todos los benches (~2 min)
python3 stress/run.py throughput dns  # solo esos
python3 stress/run.py --list
```

Requisitos: Linux (lee `/proc`), `python3` (solo biblioteca estándar) y un
límite duro de fds (`ulimit -Hn`) de al menos 1024. La suite levanta su propio
`socks5d` en `127.0.0.1:21080` (management en `:28080`) y un servidor de
origen propio: no hace falta tener nada corriendo.

## Benches

| Bench | Qué mide |
|---|---|
| `throughput` | MB/s de una conexión, en cada sentido, según el tamaño del buffer de E/S |
| `degradation` | MB/s total y por conexión con 1 a 500 conexiones en paralelo |
| `concurrency` | 100, 250 y 500 conexiones simultáneas: exitosas y latencia del handshake |
| `overcap` | Clientes por encima del tope de conexiones: esperan en el backlog y entran al liberarse lugar |
| `conn_rate` | Conexiones cortas por segundo (handshake, 1 KiB, cierre) |
| `dns` | Lo mismo pidiendo el CONNECT por nombre: costo del hilo de `getaddrinfo` |
| `latency` | Handshake SOCKS y `bobi metrics` mientras el proxy está saturado |
| `memory` | RSS de `socks5d` con 500 conexiones, inactivas y tras transferir, por tamaño de buffer |

El detalle de cada uno está en el docstring de `benches/<bench>.py`, que la
suite imprime arriba de su tabla.

## Estructura

```
run.py       elige los benches, levanta el entorno e imprime las tablas
common.py    Env (socks5d, origen, bobi, CPU y RSS desde /proc), cliente
             SOCKS mínimo y helpers de medición
benches/     un archivo por bench
```

Un bench es un módulo con un docstring (qué mide), `TITLE`, `COLUMNS` y
`run(env)`, un generador que devuelve una fila por cada medición. Para
sumar uno: crear `benches/<nombre>.py` y agregarlo a `BENCHES` en `run.py`.
