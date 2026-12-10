# TPE Protocolos de Comunicación 2026/2 — Proxy SOCKSv5

Servidor proxy SOCKSv5 ([RFC 1928](https://www.rfc-editor.org/rfc/rfc1928))
con autenticación usuario/contraseña ([RFC 1929](https://www.rfc-editor.org/rfc/rfc1929)),
métricas, registro de accesos y un protocolo propio de monitoreo y configuración (BOBI-P).

Escrito en C con sockets no bloqueantes multiplexados en un único hilo.

## Ubicación de los materiales

| Material | Ubicación |
|---|---|
| Informe | [`docs/informe.md`](docs/informe.md), [`docs/informe.pdf`](docs/informe.pdf) |
| RFC del protocolo de monitoreo (BOBI-P) | [`docs/rfc-bobi-p.txt`](docs/rfc-bobi-p.txt) |
| Código del servidor | `src/server/` (`proxy/`, `management/`, `shared/`, `main.c`) |
| Utilidades de la cátedra | `src/utils/` (buffer, selector, stm, parser, netutils, args) |
| Tests unitarios | `test/` |
| Pruebas de stress | [`stress/`](stress/README.md) |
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
make            # compila el servidor y el cliente de management
make server     # solo el servidor
make client     # solo el cliente
make test       # compila y corre los tests unitarios
make clean      # borra los artefactos generados
make DEBUG=1    # compila con -g -O0 (para gdb/valgrind)
make SANITIZE=1 # compila con AddressSanitizer + UBSan
```

Por defecto se compila con `-O2` y sin símbolos de depuración. Al cambiar entre
`DEBUG`, `SANITIZE` y el modo por defecto hay que hacer `make clean` antes.

## Artefactos generados

| Artefacto | Ubicación |
|---|---|
| Servidor | `bin/socks5d` |
| Cliente de management | `bin/bobi` |
| Tests | `bin/test/*_test` |
| Objetos intermedios | `obj/` |

## Ejecución

```sh
./bin/socks5d [OPTION]...
```

| Opción | Descripción | Default |
|---|---|---|
| `-h` | Imprime la ayuda y termina. | |
| `-a <user>:<pass>` | Administrador del servicio de management (hasta 10). Son una lista aparte de los usuarios del proxy. | |
| `-l <addr>` | Dirección donde escucha el proxy SOCKS. Con `-l ::` acepta IPv4 e IPv6 en un solo socket. | `0.0.0.0` y `::` |
| `-p <port>` | Puerto del proxy SOCKS. | `1080` |
| `-L <addr>` | Dirección donde escucha el servicio de management. | `127.0.0.1` y `::1` |
| `-P <port>` | Puerto del servicio de management. | `8080` |
| `-u <user>:<pass>` | Usuario habilitado para usar el proxy (hasta 10). | |
| `-N` | Deshabilita los disectores de credenciales (2ª entrega; hoy no tiene efecto). | habilitados |
| `-v` | Imprime la versión y termina. | |

Ejemplo:

```sh
./bin/socks5d -u juan:1234 -u ana:abcd > access.log
curl --socks5-hostname juan:1234@127.0.0.1:1080 http://www.itba.edu.ar/
```

El registro de accesos se escribe en la salida estándar (una línea por
evento, campos separados por TAB); ver la sección 2 del informe. Los mensajes
del servidor (arranque, avisos y cierre) van por la salida de error, así que
`./bin/socks5d … > accesos.log` deja en el archivo solo el registro.

Para terminar el servidor, `SIGINT` (Ctrl+C) o `SIGTERM`. Con la primera señal deja
de aceptar conexiones nuevas (SOCKS y management) y termina cuando se cierran
las que están abiertas: una descarga en curso termina normalmente. Una
segunda señal corta todas las conexiones y termina en el momento.

### Cliente de management

`bobi` habla BOBI-P (*Back-Office Bridge Interface Protocol*), el protocolo de
monitoreo y configuración (sección 2 del informe). Hace una operación por
ejecución: se conecta, se autentica con uno de los administradores de `-a`,
manda el comando, muestra la respuesta y se desconecta.

```sh
./bin/bobi [-L <addr>] [-P <port>] -a <admin>:<pass> COMANDO [ARGUMENTOS]
```

`-L` y `-P` son los mismos que los del servidor (por defecto `127.0.0.1` y
`8080`). Comandos:

| Comando | Qué hace |
|---|---|
| `metrics` | Métricas: conexiones, bytes, pedidos SOCKS por código de respuesta, autenticaciones fallidas. |
| `users` | Lista los usuarios del proxy. |
| `adduser <user> <pass>` | Agrega un usuario del proxy. |
| `deluser <user>` | Borra un usuario del proxy. |
| `passwd <user> <pass>` | Cambia la clave de un usuario. Rige desde su próxima autenticación. |
| `config` | Configuración vigente. |
| `set buffer <bytes>` | Tamaño del buffer de E/S de las conexiones nuevas (512 a 1048576). |
| `set dissectors on\|off` | Prende o apaga los disectores de credenciales. Hasta la 2ª entrega el servidor responde `UNSUPPORTED`. |

Ejemplo:

```sh
./bin/socks5d -a admin:s3cret0 -u juan:1234 > access.log &
./bin/bobi -a admin:s3cret0 adduser ana abcd
./bin/bobi -a admin:s3cret0 metrics
```

El código de salida permite usarlo desde scripts: `0` el comando se aplicó,
`1` argumentos mal escritos, `2` no se pudo conectar o se cortó la conexión,
`3` administrador o clave incorrectos, `4` el servidor rechazó el comando
(por ejemplo, el usuario ya existía). `./bin/bobi -h` muestra la ayuda.

La clave del administrador va en la línea de comandos, así que otros usuarios
de la máquina la pueden ver con `ps` mientras corre.

### Pruebas de stress

```sh
python3 stress/run.py                 # todos los benches
python3 stress/run.py throughput      # uno solo; --list los lista
```

Levanta su propio `socks5d` y un servidor de origen, y para cada bench imprime
una tabla markdown (throughput, conexiones simultáneas, latencia bajo carga,
memoria, etc.). Ver [`stress/README.md`](stress/README.md).
