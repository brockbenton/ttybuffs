CFLAGS ?= -O3 -std=c17 -Wall -Wextra -Wpedantic
STRICT_CFLAGS := -O2 -std=c17 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wnull-dereference -Wformat=2 -Werror
LDLIBS += -lm

.PHONY: all test check web serve ssh bench-browser smoke-browser clean
all: ttyworld

ttyworld: ttyworld_mt.o demo.o bench.o mesh.o term_live.o
	$(CC) $(LDFLAGS) $^ -pthread $(LDLIBS) -o $@

ttyworld_mt.o: ttyworld.c ttyworld.h font_shapes.h ttyworld_codec.h ttyworld_gi.h ttyworld_styles.h
	$(CC) $(CFLAGS) -DTTY_PTHREADS -pthread -c ttyworld.c -o $@

ttyworld.o: font_shapes.h ttyworld_codec.h ttyworld_gi.h ttyworld_styles.h
test_renderer.o: ttyworld_codec.h
ttyworld.o demo.o bench.o test_renderer.o term_live.o: ttyworld.h

test_renderer: ttyworld.o test_renderer.o
	$(CC) $(LDFLAGS) $^ -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $(LDLIBS) -o $@

mesh.o demo.o test_mesh.o: mesh.h

test_mesh: mesh.o test_mesh.o
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

test: test_renderer test_mesh
	./test_renderer
	./test_mesh

check: all web
	$(CC) $(STRICT_CFLAGS) -fsyntax-only ttyworld.c mesh.c demo.c bench.c term_live.c test_renderer.c test_mesh.c
	$(CC) -O1 -g -std=c17 -fsanitize=address,undefined -fno-omit-frame-pointer ttyworld.c test_renderer.c -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc $(LDLIBS) -o /tmp/ttyworld_san_r && /tmp/ttyworld_san_r && rm -f /tmp/ttyworld_san_r
	$(CC) -O1 -g -std=c17 -fsanitize=address,undefined -fno-omit-frame-pointer mesh.c test_mesh.c $(LDLIBS) -o /tmp/ttyworld_san_m && /tmp/ttyworld_san_m && rm -f /tmp/ttyworld_san_m
	node --check web/viewer.js
	node web/test_walk.mjs
	node tools/test_parity.mjs

WASM_CC ?= clang
web: web/ttyworld.wasm

PORT ?= 8046
serve: web
	python3 tools/serve.py $(PORT)

bench-browser smoke-browser: web
	@python -m http.server 8052 --bind 127.0.0.1 --directory web >/dev/null 2>&1 & \
	pid=$$!; trap 'kill $$pid 2>/dev/null || :' EXIT; \
	BENCH_URL=http://127.0.0.1:8052/ node tools/bench/browser.mjs $(if $(filter smoke-browser,$@),--smoke)

web/ttyworld.wasm: web/viewer.c ttyworld.c ttyworld.h font_shapes.h ttyworld_codec.h ttyworld_gi.h ttyworld_styles.h mesh.c mesh.h web/freestanding/math.h web/freestanding/string.h
	$(WASM_CC) --target=wasm32 -O3 -msimd128 -std=c17 -ffreestanding -fno-math-errno -ffp-contract=off \
		-Iweb/freestanding -nostdlib -Wl,--no-entry,--allow-undefined,--strip-all,-z,stack-size=262144 \
		web/viewer.c ttyworld.c mesh.c -o $@

LIBSSH_FLAGS := $(shell pkg-config --cflags --libs libssh 2>/dev/null || echo -I/usr/local/include -L/usr/local/lib -lssh)

ttyworld-ssh: ttyworld_ssh.c ttyworld.o mesh.o ttyworld.h mesh.h
	$(CC) $(CFLAGS) ttyworld_ssh.c ttyworld.o mesh.o -pthread $(LIBSSH_FLAGS) $(LDLIBS) -o $@

ssh: ttyworld-ssh

clean:
	rm -f *.o ttyworld ttyworld-ssh test_renderer test_mesh web/ttyworld.wasm
