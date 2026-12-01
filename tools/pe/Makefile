CC      ?= cc
BUILD   ?= ../../build/pe
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion
LDFLAGS ?= -static

.PHONY: all test crosscheck clean
all: $(BUILD)/peinfo

$(BUILD)/peinfo: peinfo.c pe.c pe.h Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) peinfo.c pe.c $(LDFLAGS) -o $@

$(BUILD)/pe_test: pe_test.c pe.c pe.h Makefile
	mkdir -p $(@D)
	$(CC) $(CFLAGS) pe_test.c pe.c $(LDFLAGS) -o $@

test: $(BUILD)/pe_test $(BUILD)/peinfo
	$(BUILD)/pe_test
	sh peinfo_test.sh $(BUILD)

# Compares peinfo with objdump on images made by the GNU linker. Needs binutils
# built with the i386pe and i386pep emulations, so it is not part of make check.
crosscheck: $(BUILD)/peinfo
	sh crosscheck.sh $(BUILD)

clean:
	rm -rf $(BUILD)
