# TPE Protocolos de Comunicación 2026/2 — Proxy SOCKSv5

Servidor proxy SOCKSv5 ([RFC 1928](https://www.rfc-editor.org/rfc/rfc1928))
con autenticación usuario/contraseña ([RFC 1929](https://www.rfc-editor.org/rfc/rfc1929)),
métricas, registro de accesos y un protocolo propio de monitoreo y configuración.
Escrito en C11 con sockets no bloqueantes multiplexados en un único hilo.

## Ubicación de los materiales

| Material | Ubicación |
|---|---|
| Informe | [`docs/informe.md`](docs/informe.md) |
| Código del servidor | `src/server/` (`proxy/`, `management/`, `shared/`, `main.c`) |
| Utilidades de la cátedra | `src/utils/` (buffer, selector, stm, parser, netutils, args) |
| Tests unitarios | `test/` |
| Pruebas de stress | [`stress/stress.py`](stress/stress.py) |
| Coordinación entre módulos | [`docs/pendientes-equipo.md`](docs/pendientes-equipo.md) |
| Makefile | `Makefile` (raíz) |

## Requisitos

- Linux (o WSL), `gcc` con soporte C11, `make`.
- Para los tests: la biblioteca [Check](https://libcheck.github.io/check/) y `pkg-config`.
- Para las pruebas de stress: `python3` (solo biblioteca estándar).

En Debian/Ubuntu:

```sh
sudo apt install build-essential check pkg-config python3
```

## Compilación

```sh
make            # compila el servidor
make test       # compila y corre los tests unitarios
make clean      # borra los artefactos generados
make SANITIZE=1 # compila con AddressSanitizer + UBSan
```

## Artefactos generados

| Artefacto | Ubicación |
|---|---|
| Servidor | `bin/socks5d` |
| Tests | `bin/test/*_test` |
| Objetos intermedios | `obj/` |

<!-- TODO (Toba): agregar el cliente de management cuando exista -->

## Ejecución

```sh
./bin/socks5d [OPTION]...
```

| Opción | Descripción | Default |
|---|---|---|
| `-h` | Imprime la ayuda y termina. | |
| `-a <user>:<pass>` | Administrador del servicio de management (hasta 10). Son una lista aparte de los usuarios del proxy. | |
| `-l <addr>` | Dirección donde escucha el proxy SOCKS. | `0.0.0.0` |
| `-p <port>` | Puerto del proxy SOCKS. | `1080` |
| `-L <addr>` | Dirección donde escucha el servicio de management. | `127.0.0.1` |
| `-P <port>` | Puerto del servicio de management. | `8080` |
| `-u <user>:<pass>` | Usuario habilitado para usar el proxy (hasta 10). | |
| `-N` | Deshabilita los disectores de credenciales. | habilitados |
| `-v` | Imprime la versión y termina. | |

Ejemplo:

```sh
./bin/socks5d -u juan:1234 -u ana:abcd > access.log
curl --socks5-hostname juan:1234@127.0.0.1:1080 http://www.itba.edu.ar/
```

El registro de accesos se escribe en la salida estándar (una línea por
evento, campos separados por TAB); ver la sección 2 del informe.

### Pruebas de stress

```sh
ulimit -n 4096
./bin/socks5d -u juan:1234 > /dev/null &
python3 stress/stress.py -n 500 -u juan -p 1234 --size 1048576
```

`stress.py --help` lista todas las opciones.
