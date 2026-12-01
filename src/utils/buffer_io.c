/**
 * buffer_io.c - I/O entre un socket no bloqueante y un `buffer'.
 */
#include <errno.h>
#include <sys/socket.h>
#include <sys/types.h>

#include "buffer_io.h"

/** clasifica un errno de recv/send */
static enum io_result
io_errno_result(void) {
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return IO_AGAIN;
    }
    return IO_ERROR;
}

enum io_result
buffer_recv(const int fd, buffer *b, size_t *n) {
    if (n != NULL) {
        *n = 0;
    }

    size_t   space;
    uint8_t *ptr = buffer_write_ptr(b, &space);
    if (space == 0) {
        // recv con 0 bytes devolvería 0 y se confundiría con EOF
        return IO_FULL;
    }

    const ssize_t r = recv(fd, ptr, space, 0);
    if (r > 0) {
        buffer_write_adv(b, r);
        if (n != NULL) {
            *n = (size_t) r;
        }
        return IO_OK;
    }
    if (r == 0) {
        return IO_EOF;
    }
    return io_errno_result();
}

enum io_result
buffer_send(const int fd, buffer *b, size_t *n) {
    if (n != NULL) {
        *n = 0;
    }

    size_t   count;
    uint8_t *ptr = buffer_read_ptr(b, &count);
    if (count == 0) {
        return IO_FULL;
    }

    const ssize_t r = send(fd, ptr, count, MSG_NOSIGNAL);
    if (r > 0) {
        buffer_read_adv(b, r);
        if (n != NULL) {
            *n = (size_t) r;
        }
        return IO_OK;
    }
    if (r == 0) {
        // no debería pasar con count > 0; se trata como "intentar de nuevo"
        return IO_AGAIN;
    }
    return io_errno_result();
}
