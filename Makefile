CFLAGS ?= -O3 -std=c17 -Wall -Wextra -Wpedantic
CPPFLAGS += -Isrc
LDLIBS += -lm
PYTHON ?= python3
LIBSSH_FLAGS := $(shell pkg-config --cflags --libs libssh 2>/dev/null || echo -I/usr/local/include -L/usr/local/lib -lssh)

HEADERS := $(wildcard src/*.h)

.PHONY: all ssh scene test clean
all: ssh

ssh: ttyworld-ssh

ttyworld-ssh: src/ttyworld_ssh.c build/ttyworld.o build/mesh.o $(HEADERS)
	$(CC) $(CPPFLAGS) $(CFLAGS) src/ttyworld_ssh.c build/ttyworld.o build/mesh.o -pthread $(LIBSSH_FLAGS) $(LDLIBS) -o $@

build/%.o: src/%.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/%.o: tests/%.c $(HEADERS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build:
	mkdir -p build

# Bake scenes/cuboulder.obj + scenes/cuboulder.scene from the committed OSM + LiDAR inputs.
scene:
	$(PYTHON) tools/build_cuboulder.py

build/test_mesh: build/mesh.o build/test_mesh.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

# test_renderer checks for allocations with GNU ld --wrap, so it only links on Linux.
build/test_renderer: build/ttyworld.o build/test_renderer.o
	$(CC) $(LDFLAGS) $^ -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $(LDLIBS) -o $@

test: build/test_mesh
	./build/test_mesh
ifeq ($(shell uname),Linux)
test: build/test_renderer
	./build/test_renderer
endif

clean:
	rm -rf build ttyworld-ssh
