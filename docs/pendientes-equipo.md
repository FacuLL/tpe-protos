# Pendientes para coordinar entre módulos

## Toba (management)

- **Autenticación de administrador.** El protocolo de management debe pedir
  usuario y clave de administrador, separados de los usuarios del proxy.
  Escuchar en `127.0.0.1` no alcanza:
  - con `-L 0.0.0.0` management queda expuesto a toda la red;
  - un usuario del proxy puede hacer `CONNECT 127.0.0.1:8080` y llegar a
    management a través del propio proxy (la conexión llega desde loopback).
- **Métricas:** `metrics_get()` devuelve una copia. Cambió el struct:
  - `failed_requests` ahora es `replies[METRICS_REPLY_CODES]` (contador por
    código REP; `replies[0]` son éxitos, la suma de `replies[1..8]` los fallos);
  - nuevo campo `log_lines_dropped`.
  - Valores derivados (bytes totales, tasa de error, uptime) se calculan al
    mostrar, no se guardan.
- **Config:** `config_set_io_buffer_size()` devuelve `false` si el valor está
  fuera de `[512, 1 MiB]`; responder error al cliente en ese caso. Los cambios
  aplican solo a conexiones nuevas.

## Facu (proxy)

- **Métricas:** `metrics_request_failed()` se reemplazó por
  `metrics_request_replied(uint8_t reply)`: llamarla siempre que se envía el
  reply del request, con el código REP (éxito o error).
- **Config:** leer `config_get()->io_buffer_size` al crear cada conexión, no
  una sola vez al arrancar.
- **Logger (ya implementado):** llamar `log_access(user, client, dest_host,
  dest_port, reply)` una vez por request, justo cuando se envía el reply (éxito
  o error). `user` NULL si no hubo autenticación; `dest_host` es el FQDN o la IP
  en texto **tal como la pidió el cliente**; `dest_port` en host byte order.
  El logger limpia los caracteres de control, no hace falta validarlos antes.
- **Métricas que faltan llamar:** `metrics_connection_opened/closed` al
  aceptar/cerrar, `metrics_add_bytes_*` en copy, `metrics_auth_failed` cuando
  `users_authenticate` da false.

## Fran (parsers, 2ª entrega)

- **Disector POP3:** reportar cada par usuario/contraseña con
  `log_credentials(user, client, dest_host, dest_port, "POP3", username,
  password)` y solo si `config_get()->disectors_enabled`. Al terminarlo, en
  `mgmt_commands.c` hacer que `SET DISSECTORS` vuelva a cambiar el flag y
  responda `+OK` (hoy responde `-ERR UNSUPPORTED`), y que `CONFIG` vuelva a
  listar `dissectors on|off`.

## Todos

- **Informe:** el borrador está en `docs/informe.md`, con un `TODO (nombre)`
  en cada sección que le toca a cada uno.
- **README:** al agregar un binario u opción nueva (p. ej. el cliente de
  management), actualizar `README.md`.
