.RECIPEPREFIX = >
CC     ?= gcc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -fPIC
LIB     = libdalw.a
OBJ     = dalw.o sha256.o intersect.o dalw_rows.o dalw_simhash.o

all: $(LIB) dalw-cli

%.o: %.c dalw.h
> $(CC) $(CFLAGS) -c $< -o $@

dalw.o: ../native/niyah_utf8.h
dalw.o dalw_rows.o dalw_simhash.o: dalw_analysis.h

$(LIB): $(OBJ)
> ar rcs $@ $^

dalw-cli: dalw_cli.c dalw_analysis.h niyah_dalw.h niyah_dalw.o $(LIB) .dalw-cli-link
> $(CC) $(CFLAGS) $(LDFLAGS) -I../native $< niyah_dalw.o $(LIB) -lm -o $@

test_dalw: test_dalw.c $(LIB)
> $(CC) $(CFLAGS) $(LDFLAGS) $< $(LIB) -lm -o $@

bench_isect: bench_isect.c $(LIB)
> $(CC) $(CFLAGS) $(LDFLAGS) $< $(LIB) -lm -o $@

test_analysis: test_analysis.c dalw_analysis.h $(LIB)
> $(CC) $(CFLAGS) $(LDFLAGS) $< $(LIB) -lm -o $@

test-bench-oom: $(LIB)
> @set -e; dir=$$(mktemp -d); trap 'rm -rf "$$dir"' EXIT; \
>   $(CC) $(CFLAGS) -Werror -Dmain=bench_isect_main -Dmalloc=bench_test_malloc -Dfree=bench_test_free -c bench_isect.c -o "$$dir/bench.o"; \
>   $(CC) $(CFLAGS) -Werror $(LDFLAGS) test_bench_oom.c "$$dir/bench.o" $(LIB) -lm -o "$$dir/test"; \
>   "$$dir/test"

.PHONY: test-bench-oom

test: test_dalw test_analysis dalw-cli test-bench-oom
> sh test_cli.sh "$(CURDIR)/dalw-cli"
> @set -e; dir=$$(mktemp -d); trap 'rm -rf "$$dir"' EXIT; cd "$$dir"; "$(CURDIR)/test_dalw"; "$(CURDIR)/test_analysis"

clean:
> rm -f *.o $(LIB) dalw-cli test_dalw bench_isect test_niyah_dalw test_niyah_dalw_json test_analysis .dalw-cli-link

.PHONY: all test clean

STRICT = -D_POSIX_C_SOURCE=200809L -Wpedantic -Werror -Wconversion -Wshadow

niyah_dalw.o: niyah_dalw.c niyah_dalw.h dalw.h ../native/niyah_search.h
> $(CC) $(CFLAGS) $(STRICT) -I../native -c $< -o $@

test_niyah_dalw: test_niyah_dalw.c niyah_dalw.o $(LIB)
> $(CC) $(CFLAGS) $(LDFLAGS) -I../native $< niyah_dalw.o $(LIB) -lm -o $@

test-adapter: test_niyah_dalw
> @set -e; dir=$$(mktemp -d); trap 'rm -rf "$$dir"' EXIT; cd "$$dir"; "$(CURDIR)/test_niyah_dalw"

.PHONY: test-adapter

niyah_dalw_json.o: niyah_dalw_json.c niyah_dalw_json.h niyah_dalw.h ../native/niyah_search.h ../native/niyah_utf8.h
> $(CC) $(CFLAGS) $(STRICT) -I../native -c $< -o $@

test_niyah_dalw_json: test_niyah_dalw_json.c niyah_dalw_json.o niyah_dalw.o $(LIB)
> $(CC) $(CFLAGS) $(LDFLAGS) -I../native $< niyah_dalw_json.o niyah_dalw.o $(LIB) -lm -o $@

test-json: test_niyah_dalw_json
> @set -e; dir=$$(mktemp -d); trap 'rm -rf "$$dir"' EXIT; cd "$$dir"; "$(CURDIR)/test_niyah_dalw_json"

.PHONY: test-json

.PHONY: windows-dll
WIN_CC ?= x86_64-w64-mingw32-gcc
windows-dll: dist/niyah_dalw.dll
dist/niyah_dalw.dll: niyah_dalw.c niyah_dalw_json.c dalw.c sha256.c intersect.c dalw.h dalw_analysis.h niyah_dalw.h niyah_dalw_json.h ../native/niyah_search.h ../native/niyah_utf8.h
> mkdir -p $(@D)
> $(WIN_CC) -std=c11 -O2 -I../native -shared -static-libgcc $(filter %.c,$^) -lm -o $@

# The root build requests a static CLI. Relink when a standalone build used different flags.
.PHONY: FORCE
.dalw-cli-link: FORCE
> @set -e; tmp=$$(mktemp .dalw-cli-link.XXXXXX); trap 'rm -f "$$tmp"' EXIT; \
>   printf '%s\n' "$(CC)" "$(CFLAGS)" "$(LDFLAGS)" > "$$tmp"; \
>   if ! cmp -s "$$tmp" $@; then mv "$$tmp" $@; fi
