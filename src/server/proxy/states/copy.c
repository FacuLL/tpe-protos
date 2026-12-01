#include "copy.h"

#include "socks5_connection.h"

unsigned copy_init(const unsigned state, struct selector_key *key) {
    (void) key;
    // TODO: armar client.copy y orig.copy (buffers cruzados, `other' apuntando
    //       al otro lado, duplex = OP_READ | OP_WRITE) y calcular intereses.
    //       Pipelining: from_client puede traer datos de la aplicación que
    //       llegaron junto con el request; si buffer_can_read(&from_client),
    //       origin_fd arranca con OP_WRITE para reenviarlos.
    return state;
}

unsigned copy_read(struct selector_key *key) {
    (void) key;
    // TODO: recv al rb del lado de key->fd; metrics_add_bytes_*
    return ERROR;
}

unsigned copy_write(struct selector_key *key) {
    (void) key;
    // TODO: send desde el wb del lado de key->fd
    return ERROR;
}
