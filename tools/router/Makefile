CC      ?= cc
BUILD   ?= ../../build/router
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -I../../third_party/yyjson
LDFLAGS ?= -static
.PHONY: all test clean
all: $(BUILD)/niyah-router
$(BUILD)/niyah-router: niyah_router.c ../../third_party/yyjson/yyjson.c ../../third_party/yyjson/yyjson.h Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) niyah_router.c ../../third_party/yyjson/yyjson.c $(LDFLAGS) -lm -o $@
test: $(BUILD)/niyah-router
	cd ../.. && ./build/router/niyah-router --selftest
clean:
	rm -rf $(BUILD)
