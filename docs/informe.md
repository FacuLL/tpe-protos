# Informe — TPE Protocolos de Comunicación 2026/2: Proxy SOCKSv5

> Borrador. El orden de las secciones es el que exige el enunciado.
> Las secciones marcadas `TODO (nombre)` las completa el responsable del módulo.

## 1. Índice

1. Índice
2. Descripción detallada de los protocolos y aplicaciones desarrolladas
3. Problemas encontrados durante el diseño y la implementación
4. Limitaciones de la aplicación
5. Posibles extensiones
6. Conclusiones
7. Ejemplos de prueba
8. Guía de instalación
9. Instrucciones para la configuración
10. Ejemplos de configuración y monitoreo
11. Documento de diseño del proyecto

## 2. Descripción detallada de los protocolos y aplicaciones desarrolladas

### 2.1 Servidor proxy SOCKSv5

TODO (Facu / Fran): estados de la conexión (hello, auth, request, resolución,
connect, copy), comandos y tipos de dirección soportados, códigos REP con que
se informa cada fallo, reintento con la siguiente dirección cuando un FQDN
resuelve a varias.

### 2.2 Protocolo de monitoreo y configuración

TODO (Toba): especificación completa del protocolo (formato de mensajes,
comandos, respuestas, códigos de error, autenticación de administrador) y
descripción del cliente.

### 2.3 Métricas

Volátiles (se reinician con el servidor), expuestas por management:

| Métrica | Descripción |
|---|---|
| `start_time` | momento de arranque (permite calcular el uptime) |
| `historic_connections` | conexiones SOCKS aceptadas desde el arranque |
| `current_connections` | conexiones SOCKS abiertas ahora |
| `max_concurrent_connections` | máximo de conexiones simultáneas alcanzado |
| `bytes_client_to_origin` | bytes enviados por los clientes hacia los destinos |
| `bytes_origin_to_client` | bytes recibidos de los destinos hacia los clientes |
| `replies[0..8]` | respuestas enviadas por cada código REP de RFC 1928 (`replies[0]` son éxitos) |
| `auth_failures` | intentos de autenticación fallidos |
| `log_lines_dropped` | líneas del registro descartadas por tener la cola llena |

Los valores derivados (bytes totales, tasa de error, uptime) se calculan al
mostrarlos y no se almacenan, para no duplicar estado.

### 2.4 Registro de accesos

Una línea por evento en la salida estándar, campos separados por TAB, hora en
UTC (ISO 8601):

```
2026-11-30T18:04:05Z  A  juan  192.168.0.5:51234  www.itba.edu.ar:443  00
2026-11-30T18:04:09Z  P  juan  192.168.0.5:51240  pop.test:110  POP3  ana  secreto
```

| Campo | Contenido |
|---|---|
| 1 | fecha y hora UTC |
| 2 | tipo: `A` acceso, `P` credenciales capturadas por un disector |
| 3 | usuario autenticado (`-` si no hubo autenticación) |
| 4 | dirección y puerto del cliente |
| 5 | destino pedido (FQDN o IP) y puerto |
| 6 | `A`: código REP en hexadecimal · `P`: protocolo |
| 7, 8 | solo `P`: usuario y contraseña capturados |

Permite responder "¿quién se conectó a tal sitio y cuándo?" con herramientas
estándar (`grep`, `cut`, `awk`). Los caracteres de control de los campos que
vienen de la red se reemplazan por `?`, para que nadie pueda inyectar líneas
falsas en el registro.

### 2.5 Usuarios y configuración en tiempo de ejecución

- Usuarios: hasta 128, en memoria. Se cargan con `-u` y management puede dar
  altas, bajas y cambios de contraseña sin reiniciar. Nombre y contraseña de 1
  a 255 caracteres imprimibles (límite de RFC 1929); el nombre no admite `:`.
- Configuración: tamaño de los buffers de I/O por conexión (entre 512 B y
  1 MiB, por defecto 4 KiB). Los disectores de credenciales on/off son de la
  2ª entrega: hasta entonces `SET DISSECTORS` responde `-ERR UNSUPPORTED`.
- Los cambios aplican a las conexiones **nuevas**; las abiertas conservan los
  valores con que se crearon (incluido un usuario ya autenticado al que se da
  de baja).

## 3. Problemas encontrados durante el diseño y la implementación

- `stm.h` de la cátedra definía una variable global `key` en el header, lo que
  provocaba un error de "multiple definition" al enlazar más de un `.c` que lo
  incluyera. Se reemplazó por una declaración adelantada.
- Escritura del registro sin bloquear: escribir directo en un archivo o una
  terminal puede bloquear el único hilo del servidor. Se resolvió con una cola
  en memoria volcada vía selector (ver sección 11).
- TODO (todos): agregar los problemas de cada módulo.

## 4. Limitaciones de la aplicación

- **Máximo de descriptores:** el selector usa `select(2)`, limitado a
  `FD_SETSIZE` = 1024 descriptores. Cada cliente SOCKS usa 2 (cliente y
  destino), por lo que el máximo teórico ronda los 500 clientes simultáneos.
  TODO (Renzo): confirmar con las pruebas de stress.
- Métricas, usuarios agregados por management y cambios de configuración no
  persisten al reiniciar.
- Las contraseñas de los usuarios se guardan en texto plano en memoria
  (RFC 1929 además las transmite en texto plano).
- El registro de accesos se vuelca de forma no bloqueante, pero sobre un
  archivo regular `write(2)` puede demorar si el disco está lento (Linux nunca
  devuelve `EAGAIN` para archivos regulares).
- Si la cola del registro (64 KiB) se llena, se descartan líneas enteras
  (contadas en `log_lines_dropped`); si el servidor termina abruptamente se
  pierden las líneas aún encoladas.
- Las direcciones IPv6 del registro se muestran como `::1:51234` (sin
  corchetes), que es ambiguo.
- TODO (todos): limitaciones de cada módulo.

## 5. Posibles extensiones

- Reemplazar `select(2)` por `poll(2)`/`epoll(7)` para superar los 1024
  descriptores.
- Persistir usuarios y configuración en un archivo.
- Guardar las contraseñas como hash con sal (p. ej. bcrypt).
- Elegir el archivo del registro por línea de comandos y rotarlo.
- Límite configurable de conexiones simultáneas.
- TODO (todos).

## 6. Conclusiones

TODO (todos, al final).

## 7. Ejemplos de prueba

### 7.1 Tests unitarios

`make test` corre los tests con Check: utilidades de la cátedra, `users`
(alta, baja, validación, capacidad) y `logger` (escritura vía selector,
limpieza de campos, descarte con la cola llena).

### 7.2 Pruebas de stress

`stress/stress.py` abre N clientes SOCKS concurrentes; cada uno se autentica,
hace CONNECT a un servidor destino local que levanta el propio script, espera
a que **todos** estén conectados (así las conexiones son simultáneas y no
solo seguidas) y descarga `--size` bytes. Reporta exitosos, latencia del
handshake (p50/p99), throughput agregado y errores agrupados.

TODO (Renzo): resultados cuando el proxy esté completo:

| Clientes | Exitosos | Handshake p50 | Handshake p99 | Throughput |
|---|---|---|---|---|
| 100 | | | | |
| 500 | | | | |
| 1000 | | | | |

¿Cuál es la máxima cantidad de conexiones simultáneas? ¿Cómo se degrada el
throughput? TODO.

### 7.3 Pruebas manuales

TODO: ejemplos con `curl --socks5-hostname`, fallos (puerto cerrado, host
inexistente, contraseña incorrecta) y el REP obtenido en cada caso.

## 8. Guía de instalación

Ver [`README.md`](../README.md): requisitos, `make` y ubicación de los
artefactos.

## 9. Instrucciones para la configuración

Opciones de línea de comandos: ver [`README.md`](../README.md).
TODO (Toba): configuración en tiempo de ejecución con el cliente de management.

## 10. Ejemplos de configuración y monitoreo

TODO (Toba): sesiones de ejemplo con el cliente (métricas, alta/baja de
usuarios, cambio de tamaño de buffer).

## 11. Documento de diseño del proyecto

### 11.1 Arquitectura

```
                     ┌──────────── socks5d (un hilo + hilo DNS) ─────────────┐
 clientes SOCKS ────►│ proxy/ (socks5nio + parsers + estados)                │
                     │        │ usa                                          │
                     │        ▼                                              │
                     │ shared/  users · metrics · config · logger ──► stdout │
                     │        ▲                                              │
 cliente admin ─────►│ management/ (mgmt)                                    │
                     │                                                       │
                     │ utils/ selector (select) · stm · buffer · parser      │
                     └───────────────────────────────────────────────────────┘
```

- Un único hilo atiende todos los sockets con el selector (I/O no bloqueante
  multiplexada). La resolución DNS, que bloquea, corre en otro hilo y avisa al
  selector con `selector_notify_block`.
- Los módulos de `shared/` guardan su estado en variables `static` (solo se
  modifican a través de sus funciones) y no usan mutex: por contrato se
  invocan únicamente desde el hilo del selector, nunca desde el hilo DNS.

### 11.2 Registro de accesos (logger)

```
log_access() ─► arma la línea ─► cola en memoria (64 KiB) ─► OP_WRITE ─► write()
                                   └─ no entra: se descarta y se cuenta
```

- La cola es el `buffer` de la cátedra. Las líneas entran enteras o no entran.
- Al encolar se pide `OP_WRITE`; cuando la cola se vacía se vuelve a
  `OP_NOOP` para que el selector no despierte en cada vuelta.
- Las escrituras parciales avanzan solo lo escrito; el resto queda para el
  próximo aviso del selector.
- Al terminar (`logger_destroy`) el fd vuelve a modo bloqueante, se vuelca lo
  pendiente y se restauran los flags originales (stdout es compartido con la
  terminal).

### 11.3 Proxy y management

TODO (Facu / Fran / Toba): diagramas de estados.
