/**
 * stm.c - pequeño motor de maquina de estados donde los eventos son los
 *         del selector.c
 */
#include <stdlib.h>
#include "stm.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

void
stm_init(struct state_machine *stm) {
    // verificamos que los estados son correlativos, y que están bien asignados.
    for(unsigned i = 0 ; i <= stm->max_state; i++) {
        if(i != stm->states[i].state) {
            abort();
        }
    }

    if(stm->initial < stm->max_state) {
        stm->current = NULL;
    } else {
        abort();
    }
}

/**
 * pasa al estado `next' y ejecuta su on_arrival. Si on_arrival pide otro
 * estado, sigue saltando hasta que uno se quede en el suyo.
 */
inline static
void jump(struct state_machine *stm, unsigned next, struct selector_key *key) {
    for(;;) {
        if(next > stm->max_state) {
            abort();
        }
        if(stm->current == stm->states + next) {
            return;
        }
        if(stm->current != NULL && stm->current->on_departure != NULL) {
            stm->current->on_departure(stm->current->state, key);
        }
        stm->current = stm->states + next;

        if(NULL == stm->current->on_arrival) {
            return;
        }
        next = stm->current->on_arrival(stm->current->state, key);
    }
}

inline static void
handle_first(struct state_machine *stm, struct selector_key *key) {
    if(stm->current == NULL) {
        jump(stm, stm->initial, key);
    }
}

unsigned
stm_handler_read(struct state_machine *stm, struct selector_key *key) {
    handle_first(stm, key);
    if(stm->current->on_read_ready == 0) {
        abort();
    }
    const unsigned int ret = stm->current->on_read_ready(key);
    jump(stm, ret, key);

    return stm->current->state;   // puede diferir de ret si on_arrival saltó
}

unsigned
stm_handler_write(struct state_machine *stm, struct selector_key *key) {
    handle_first(stm, key);
    if(stm->current->on_write_ready == 0) {
        abort();
    }
    const unsigned int ret = stm->current->on_write_ready(key);
    jump(stm, ret, key);

    return stm->current->state;   // puede diferir de ret si on_arrival saltó
}

unsigned
stm_handler_block(struct state_machine *stm, struct selector_key *key) {
    handle_first(stm, key);
    if(stm->current->on_block_ready == 0) {
        abort();
    }
    const unsigned int ret = stm->current->on_block_ready(key);
    jump(stm, ret, key);

    return stm->current->state;   // puede diferir de ret si on_arrival saltó
}

void
stm_handler_close(struct state_machine *stm, struct selector_key *key) {
    if(stm->current != NULL && stm->current->on_departure != NULL) {
        stm->current->on_departure(stm->current->state, key);
    }
}

unsigned
stm_handler_timeout(struct state_machine *stm, struct selector_key *key, const unsigned fallback) {
    handle_first(stm, key);
    const unsigned int ret = stm->current->on_timeout != NULL
                           ? stm->current->on_timeout(key)
                           : fallback;
    jump(stm, ret, key);

    return stm->current->state;   // puede diferir de ret si on_arrival saltó
}

unsigned
stm_state(struct state_machine *stm) {
    unsigned ret = stm->initial;
    if(stm->current != NULL) {
        ret= stm->current->state;
    }
    return ret;
}
