# TPE Protocolos de Comunicación 2026/2 - proxy SOCKSv5
#
# Targets:
#   make / make all    compila el servidor (bin/socks5d) y el cliente de management (bin/bobi)
#   make server        compila solo el servidor
#   make client        compila solo el cliente
#   make test          compila y corre los tests unitarios (requiere libcheck)
#   make clean         borra los artefactos generados
#
# Opciones:
#   make DEBUG=1       compila con símbolos de depuración y sin optimizar (-g -O0), para gdb/valgrind
#   make SANITIZE=1    compila con AddressSanitizer + UBSan (incluye -g)
#
# Al cambiar de opción hay que hacer `make clean` antes: los .o no dependen de los flags.

CC       := gcc
# todas las carpetas de src/ son include path: agregar una carpeta no requiere tocar el Makefile
# (por eso los nombres de los headers tienen que ser únicos en todo src/)
INC_DIRS := $(shell find src -type d)
CPPFLAGS := -D_POSIX_C_SOURCE=200112L $(addprefix -I,$(INC_DIRS))
CFLAGS   := -std=c11 -pedantic -pedantic-errors -Wall -Wextra -pthread -MMD -MP
LDFLAGS  := -pthread
LDLIBS   :=

ifeq ($(DEBUG),1)
CFLAGS  += -g -O0
else ifeq ($(SANITIZE),1)
CFLAGS  += -g -O1
else
CFLAGS  += -O2
endif

ifeq ($(SANITIZE),1)
CFLAGS  += -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

SRC_DIR  := src
OBJ_DIR  := obj
BIN_DIR  := bin

# sources

UTILS_SRC  := $(wildcard $(SRC_DIR)/utils/*.c)
SERVER_SRC := $(shell find $(SRC_DIR)/server -name '*.c')
CLIENT_SRC := $(shell find $(SRC_DIR)/client -name '*.c')

UTILS_OBJ  := $(UTILS_SRC:$(SRC_DIR)/%.c=$(OBJ_DIR)/%.o)
SERVER_OBJ := $(SERVER_SRC:$(SRC_DIR)/%.c=$(OBJ_DIR)/%.o)
CLIENT_OBJ := $(CLIENT_SRC:$(SRC_DIR)/%.c=$(OBJ_DIR)/%.o)

SERVER_BIN := $(BIN_DIR)/socks5d
CLIENT_BIN := $(BIN_DIR)/bobi

# targets

.PHONY: all server client test clean

all: server client

server: $(SERVER_BIN)

client: $(CLIENT_BIN)

$(SERVER_BIN): $(SERVER_OBJ) $(UTILS_OBJ) | $(BIN_DIR)
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

# el cliente no usa nada de utils/: es bloqueante y no necesita el selector
$(CLIENT_BIN): $(CLIENT_OBJ) | $(BIN_DIR)
	$(CC) $(LDFLAGS) $^ -o $@ $(LDLIBS)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(BIN_DIR):
	@mkdir -p $@

#  tests

TEST_DIR   := test
TEST_BIN   := $(BIN_DIR)/test
# sin pkg-config: en Debian/Ubuntu libcheck es solo estática y además necesita libsubunit
CHECK_LIBS := $(shell pkg-config --libs check 2>/dev/null || echo -lcheck -lm -lrt -pthread \
                $$(ldconfig -p 2>/dev/null | grep -q libsubunit && echo -lsubunit))
U          := $(SRC_DIR)/utils
P          := $(SRC_DIR)/server/proxy/parsers

TESTS := buffer_test netutils_test selector_test stm_test users_test logger_test \
         hello_parser_test auth_parser_test request_parser_test

$(TEST_BIN)/buffer_test:       $(TEST_DIR)/buffer_test.c
$(TEST_BIN)/netutils_test:     $(TEST_DIR)/netutils_test.c     $(U)/netutils.c $(U)/buffer.c
$(TEST_BIN)/selector_test:     $(TEST_DIR)/selector_test.c
$(TEST_BIN)/stm_test:          $(TEST_DIR)/stm_test.c          $(U)/stm.c
$(TEST_BIN)/users_test:        $(TEST_DIR)/users_test.c        $(SRC_DIR)/server/shared/users.c
$(TEST_BIN)/logger_test:       $(TEST_DIR)/logger_test.c       $(SRC_DIR)/server/shared/logger.c $(SRC_DIR)/server/shared/metrics.c $(U)/selector.c $(U)/buffer.c $(U)/netutils.c
$(TEST_BIN)/hello_parser_test: $(TEST_DIR)/hello_parser_test.c $(P)/hello_parser.c $(U)/buffer.c
$(TEST_BIN)/auth_parser_test:  $(TEST_DIR)/auth_parser_test.c  $(P)/auth_parser.c  $(U)/buffer.c
$(TEST_BIN)/request_parser_test: $(TEST_DIR)/request_parser_test.c $(P)/request_parser.c $(U)/buffer.c

$(TEST_BIN)/%:
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) -I$(TEST_DIR) $(filter-out -MMD -MP,$(CFLAGS)) $^ -o $@ $(LDFLAGS) $(CHECK_LIBS)

test: $(addprefix $(TEST_BIN)/,$(TESTS))
	@set -e; for t in $^; do echo "== $$t"; ./$$t; done

# misc

clean:
	rm -rf $(OBJ_DIR) $(BIN_DIR)

-include $(SERVER_OBJ:.o=.d) $(CLIENT_OBJ:.o=.d) $(UTILS_OBJ:.o=.d)
