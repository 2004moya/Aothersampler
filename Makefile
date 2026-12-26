# Build against LLSM2 + its deps. Run scripts/bootstrap_deps.sh once first.
DEPS ?= deps
CC ?= gcc
CFLAGS ?= -O3 -std=c99 -Wall -Wextra -fopenmp -fPIC -DFP_TYPE=float
INCLUDES = -I$(DEPS)/include -I$(DEPS)/include/libllsm2
LDLIBS = $(DEPS)/lib/libllsm2.a $(DEPS)/lib/libpyin.a $(DEPS)/lib/libgvps.a $(DEPS)/lib/libciglet.a -lm -pthread -fopenmp

SRC = src/main.c src/wavio.c src/utau.c src/llsm_render.c
OBJ = $(SRC:.c=.o)
BIN = resampler

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $(OBJ) $(LDLIBS)

%.o: %.c
	$(CC) $(CFLAGS) $(INCLUDES) -c $< -o $@

clean:
	rm -f $(OBJ) $(BIN) resampler.exe
	rm -rf build/win32

win32:
	./scripts/build_win32.sh

.PHONY: all clean win32
