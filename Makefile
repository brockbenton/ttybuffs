CFLAGS ?= -O3 -std=c17 -Wall -Wextra -Wpedantic
LDLIBS += -lm
PYTHON ?= python3
LIBSSH_FLAGS := $(shell pkg-config --cflags --libs libssh 2>/dev/null || echo -I/usr/local/include -L/usr/local/lib -lssh)

.PHONY: all ssh scene test clean
all: ssh

ssh: ttyworld-ssh

ttyworld-ssh: ttyworld_ssh.c ttyworld.o mesh.o ttyworld.h mesh.h
	$(CC) $(CFLAGS) ttyworld_ssh.c ttyworld.o mesh.o -pthread $(LIBSSH_FLAGS) $(LDLIBS) -o $@

ttyworld.o: ttyworld.c ttyworld.h font_shapes.h ttyworld_codec.h ttyworld_gi.h ttyworld_styles.h
mesh.o: mesh.c mesh.h

# Bake scenes/cuboulder.obj + scenes/cuboulder.scene from the committed OSM + LiDAR inputs.
scene:
	$(PYTHON) tools/build_cuboulder.py

test_mesh: mesh.o test_mesh.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

# test_renderer checks for allocations with GNU ld --wrap, so it only links on Linux.
test_renderer: ttyworld.o test_renderer.o
	$(CC) $(LDFLAGS) $^ -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $(LDLIBS) -o $@

test: test_mesh
	./test_mesh
ifeq ($(shell uname),Linux)
test: test_renderer
	./test_renderer
endif

clean:
	rm -f *.o ttyworld-ssh test_mesh test_renderer
