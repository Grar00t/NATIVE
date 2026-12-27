CC      ?= cc
HOSTCC  ?= $(CC)
NASM    ?= nasm
OBJDUMP ?= objdump
LD      ?= ld
QEMU    ?= qemu-system-x86_64
WAT2WASM ?= wat2wasm
WAST2JSON ?= wast2json
SPECTEST ?= spectest-interp
FT_CFLAGS ?= -I/usr/include/freetype2
FT_LIBS   ?= -lfreetype
BUILD   ?= ../build/compat
CLANG    ?= clang
LLD_LINK ?= lld-link
DLLTOOL  ?= llvm-dlltool

HOST_CFLAGS := -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror
SAN_CFLAGS  := -std=c11 -O2 -g -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
FREE_CFLAGS := -std=c11 -Os -Wall -Wextra -Wpedantic -Werror -ffreestanding -nostdlib \
               -fno-builtin -fno-builtin-memcpy -fno-builtin-memset -fno-stack-protector \
               -fno-pic -fno-pie -mno-red-zone -m64 -mgeneral-regs-only \
               -fno-tree-loop-distribute-patterns -DPE_FREESTANDING

SRCS := mem_pool.c pe_loader.c pe_page_permissions.c test_pe_loader.c
HDRS := err.h mem_pool.h pe_loader.h pe_page_permissions.h

TEXT_DIR   := ../desktop/text
SHEEN_DIR  := ../desktop/third_party/sheenbidi
ATLAS_FONTS := $(wildcard ../desktop/third_party/fonts/*.ttf)
SHEEN_DEFS := -DSB_CONFIG_DISABLE_SCRATCH_MEMORY -DNDEBUG \
              -Dmalloc=text_arena_malloc -Drealloc=text_arena_realloc -Dfree=text_arena_free
SHEEN_USED := SBAlgorithmCreate SBAlgorithmCreateParagraph SBAlgorithmRelease \
              SBParagraphCreateLine SBParagraphGetLength SBParagraphRelease \
              SBLineGetRunCount SBLineGetRunsPtr SBLineRelease SBMirrorLocatorCreate \
              SBMirrorLocatorLoadLine SBMirrorLocatorGetAgent SBMirrorLocatorMoveNext \
              SBMirrorLocatorRelease
SHEEN_FILES := $(shell find $(SHEEN_DIR) -name '*.[ch]')
SHEEN_SRCS  := $(patsubst $(SHEEN_DIR)/Source/%,%,$(filter-out $(SHEEN_DIR)/Source/SheenBidi.c, \
               $(filter $(SHEEN_DIR)/Source/%.c,$(SHEEN_FILES))))
SHEEN_HOST_OBJS := $(addprefix $(BUILD)/sheenbidi-host/,$(SHEEN_SRCS:.c=.o))
SHEEN_FREE_OBJS := $(addprefix $(BUILD)/sheenbidi-free/,$(SHEEN_SRCS:.c=.o))

WIN32_SRCS := win32_dispatch.c kernel32_stubs.c kernel32_extra.c user32_gdi_bridge.c user32_controls.c user32_text.c gdi32_draw.c msvcrt_stubs.c win32_crt_more.c \
              win32_extra_dlls1.c win32_shlwapi.c win32_shell32.c win32_msvcp60.c win32_media_net.c
WIN32_HDRS := user32_internal.h win32_abi.h win32_dispatch.h win32_internal.h kernel32_extra.h
WIN32_WRAP_LDFLAGS :=

# Module set and unwinder. Their test runs real PE files built by clang and lld-link.
MOD_SRCS := mem_pool.c pe_loader.c pe_page_permissions.c pe_modules.c pe_unwind.c test_pe_modules.c
MOD_HDRS := err.h mem_pool.h pe_loader.h pe_page_permissions.h pe_modules.h pe_unwind.h

FX_DIR    := fixtures
FX_BUILD  := $(BUILD)/fixtures
FX_CFLAGS := -target x86_64-pc-windows-msvc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
             -ffreestanding -fno-builtin -fno-stack-protector -mno-stack-arg-probe -funwind-tables
FX_LINK   := $(LLD_LINK) /nologo /nodefaultlib /machine:x64 /Brepro
FX_DLL    := $(FX_LINK) /dll /entry:DllMain
FX_FILES  := $(addprefix $(FX_BUILD)/,fx_base.dll fx_mid.dll fx_cyc_a.dll fx_cyc_b.dll fx_fail.dll \
             fx_unwind.dll fx_app.exe)

.PHONY: all test test-user32 test-host test-modules test-modules-san test-p1 test-p2 test-elf test-wat test-win32-host test-win32-runner test-win32-extra test-win32-dlls test-win32-san test-win32-elf test-win32-wat sanitize freestanding-check check-freestanding-objdump check-win32-objdump clean
all: $(BUILD)/test_pe_loader $(BUILD)/win32_e2e_test $(BUILD)/win32_host_runner $(BUILD)/kernel32_extra_test $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/scrub_avx512.o: scrub_avx512.asm | $(BUILD)
	$(NASM) -f elf64 -Werror $< -o $@

$(BUILD)/test_pe_loader: $(SRCS) $(HDRS) $(BUILD)/scrub_avx512.o Makefile | $(BUILD)
	$(CC) $(HOST_CFLAGS) $(SRCS) $(BUILD)/scrub_avx512.o -o $@

$(BUILD)/test_pe_loader_san: $(SRCS) $(HDRS) $(BUILD)/scrub_avx512.o Makefile | $(BUILD)
	$(CC) $(SAN_CFLAGS) $(SRCS) $(BUILD)/scrub_avx512.o -o $@

$(BUILD)/test_pe_page_permissions_san: pe_page_permissions.c test_pe_page_permissions.c $(HDRS) Makefile | $(BUILD)
	$(CC) $(SAN_CFLAGS) pe_page_permissions.c test_pe_page_permissions.c -o $@

$(BUILD)/free_mem_pool.o: mem_pool.c err.h mem_pool.h Makefile | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/free_pe_loader.o: pe_loader.c err.h mem_pool.h pe_loader.h pe_page_permissions.h Makefile | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/free_pe_page_permissions.o: pe_page_permissions.c err.h mem_pool.h pe_loader.h pe_page_permissions.h Makefile | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/free_test_pe_loader.o: test_pe_loader.c err.h mem_pool.h pe_loader.h Makefile | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/entry.o: entry.asm | $(BUILD)
	$(NASM) -f elf64 -Werror $< -o $@

$(BUILD)/free_pe_modules.o: pe_modules.c err.h mem_pool.h pe_loader.h pe_modules.h Makefile | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/free_pe_unwind.o: pe_unwind.c err.h mem_pool.h pe_loader.h pe_unwind.h Makefile | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

# The module set and unwinder are linked in, unreferenced, so a libc call in them fails
# the link like one in the loader.
FREE_OBJS := $(BUILD)/free_mem_pool.o $(BUILD)/free_pe_loader.o $(BUILD)/free_pe_page_permissions.o \
             $(BUILD)/free_test_pe_loader.o $(BUILD)/scrub_avx512.o \
             $(BUILD)/free_pe_modules.o $(BUILD)/free_pe_unwind.o

# No undefined symbol is allowed, so a hidden libc dependency fails the link.
$(BUILD)/test_pe_loader.elf: $(BUILD)/entry.o $(FREE_OBJS) linker.ld Makefile
	$(LD) -m elf_x86_64 -nostdlib -static -z noexecstack -z max-page-size=4096 --fatal-warnings \
	    -T linker.ld $(BUILD)/entry.o $(FREE_OBJS) -o $@

# memcpy, memmove and memset must not have been compiled into calls to themselves or each
# other. Only the linked file names the call targets; an object still holds relocations.
define check_freestanding_elf
	@set -eu; \
	$(OBJDUMP) -d $(1) > $(2); \
	awk '/^[0-9a-f]+ <.*>:$$/ { f = $$2; gsub(/[<>:]/, "", f) } \
	     /(call|jmp)q? / && (f == "memcpy" || f == "memmove" || f == "memset") \
	         && /<mem(cpy|move|set)>/ { print f ": " $$0; bad = 1 } \
	     /^[0-9a-f]+ <mem(cpy|move|set)>:$$/ { ++seen } \
	     END { exit bad || seen != 3 }' $(2); \
	echo "$(3)=PASS"
endef

check-freestanding-objdump freestanding-check: $(BUILD)/test_pe_loader.elf
	$(call check_freestanding_elf,$<,$(BUILD)/test_pe_loader.dis,FREESTANDING_OBJDUMP_CHECK)

check-win32-objdump: $(BUILD)/test_win32.elf
	$(call check_freestanding_elf,$<,$(BUILD)/test_win32.dis,WIN32_OBJDUMP_CHECK)

# Exit 33 is the guest's success value; a triple fault exits 0 and fails.
test-elf: $(BUILD)/test_pe_loader.elf
	@status=0; timeout 60 $(QEMU) -machine pc,accel=tcg -nic none -kernel $< -serial stdio \
	    -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
	    </dev/null || status=$$?; \
	if [ "$$status" -ne 33 ]; then echo "COMPAT_ELF_TEST=FAIL exit=$$status" >&2; exit 1; fi; \
	echo "COMPAT_ELF_TEST=PASS exit=33"

$(BUILD)/loader.wasm: loader.wat | $(BUILD)
	$(WAT2WASM) $< -o $@

test-wat: $(BUILD)/loader.wasm loader_test.wast
	cat loader.wat loader_test.wast > $(BUILD)/loader_test.wast
	$(WAST2JSON) $(BUILD)/loader_test.wast -o $(BUILD)/loader_test.json
	$(SPECTEST) $(BUILD)/loader_test.json
	@echo "COMPAT_WAT_TEST=PASS"

$(BUILD)/win32_trampoline.o: win32_trampoline.asm | $(BUILD)
	$(NASM) -f elf64 -Werror $< -o $@

$(BUILD)/test_cli.exe: test_cli.asm pe64_macros.inc | $(BUILD)
	$(NASM) -f bin -Werror $< -o $@

$(BUILD)/test_gui.exe: test_gui.asm pe64_macros.inc | $(BUILD)
	$(NASM) -f bin -Werror $< -o $@

$(BUILD)/test_unresolved.exe: test_unresolved.asm pe64_macros.inc | $(BUILD)
	$(NASM) -f bin -Werror $< -o $@

$(BUILD)/atlas: $(TEXT_DIR)/atlas.c | $(BUILD)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L $(FT_CFLAGS) $< -o $@ $(FT_LIBS)

$(BUILD)/atlas.h: $(BUILD)/atlas $(TEXT_DIR)/atlas.spec $(ATLAS_FONTS)
	@out=$$(cd $(dir $@) && pwd)/atlas.h; cov=$$(cd $(dir $@) && pwd)/coverage.tsv; tool=$$(cd $(dir $<) && pwd)/atlas; \
	(cd .. && "$$tool" desktop/text/atlas.spec "$$out" --coverage "$$cov")

$(SHEEN_HOST_OBJS): $(BUILD)/sheenbidi-host/%.o: $(SHEEN_DIR)/Source/%.c $(SHEEN_FILES)
	mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(SHEEN_DEFS) -I$(SHEEN_DIR)/Headers -I$(SHEEN_DIR)/Source -c $< -o $@

$(BUILD)/text_host.o: $(TEXT_DIR)/text.c $(TEXT_DIR)/text.h $(TEXT_DIR)/arabic_forms.h $(TEXT_DIR)/utf8.h $(BUILD)/atlas.h | $(BUILD)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -I$(BUILD) -I$(SHEEN_DIR)/Headers -c $< -o $@

$(BUILD)/media_host.o: ../desktop/media.c ../desktop/media.h | $(BUILD)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -c $< -o $@

$(BUILD)/win32_e2e_test: win32_e2e_test.c $(WIN32_SRCS) $(WIN32_HDRS) mem_pool.c pe_loader.c pe_page_permissions.c $(HDRS) \
                         $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o \
                         $(BUILD)/text_host.o $(BUILD)/media_host.o $(SHEEN_HOST_OBJS) $(BUILD)/atlas.h Makefile | $(BUILD)
	$(CC) $(HOST_CFLAGS) -I. -I$(BUILD) -I$(TEXT_DIR) -I../desktop \
	    win32_e2e_test.c $(WIN32_SRCS) mem_pool.c pe_loader.c pe_page_permissions.c \
	    $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o \
	    $(BUILD)/text_host.o $(BUILD)/media_host.o $(SHEEN_HOST_OBJS) $(WIN32_WRAP_LDFLAGS) -o $@

$(BUILD)/kernel32_extra_test: kernel32_extra_test.c kernel32_extra.c kernel32_stubs.c win32_dispatch.c \
                              user32_gdi_bridge.c user32_controls.c user32_text.c gdi32_draw.c msvcrt_stubs.c win32_crt_more.c win32_extra_dlls1.c win32_shlwapi.c win32_shell32.c win32_msvcp60.c win32_media_net.c mem_pool.c pe_loader.c pe_page_permissions.c $(HDRS) $(WIN32_HDRS) \
                              $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o Makefile | $(BUILD)
	$(CC) $(HOST_CFLAGS) -I. kernel32_extra_test.c win32_dispatch.c kernel32_stubs.c kernel32_extra.c \
	    user32_gdi_bridge.c user32_controls.c user32_text.c gdi32_draw.c msvcrt_stubs.c win32_crt_more.c win32_extra_dlls1.c win32_shlwapi.c win32_shell32.c win32_msvcp60.c win32_media_net.c mem_pool.c pe_loader.c pe_page_permissions.c $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o \
	    $(WIN32_WRAP_LDFLAGS) -o $@

$(BUILD)/win32_host_runner: win32_host_runner.c $(WIN32_SRCS) $(WIN32_HDRS) mem_pool.c pe_loader.c pe_page_permissions.c $(HDRS) \
                         $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o Makefile | $(BUILD)
	$(CC) $(HOST_CFLAGS) -I. win32_host_runner.c $(WIN32_SRCS) mem_pool.c pe_loader.c pe_page_permissions.c \
	    $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o $(WIN32_WRAP_LDFLAGS) -o $@

test-win32-runner: $(BUILD)/win32_host_runner $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe
	@$(BUILD)/win32_host_runner --timeout-ms 5000 $(BUILD)/test_cli.exe; rc=$$?; \
	if [ "$$rc" -ne 42 ]; then echo "WIN32_RUNNER_CLI_TEST=FAIL exit=$$rc" >&2; exit 1; fi
	$(BUILD)/win32_host_runner --timeout-ms 5000 $(BUILD)/test_gui.exe
	@$(BUILD)/win32_host_runner --timeout-ms 5000 $(BUILD)/test_unresolved.exe; rc=$$?; \
	if [ "$$rc" -ne 127 ]; then echo "WIN32_RUNNER_TRAP_TEST=FAIL exit=$$rc" >&2; exit 1; fi; \
	echo "WIN32_RUNNER_TEST=PASS"

$(BUILD)/sheenbidi-host-san/%.o: $(SHEEN_DIR)/Source/%.c $(SHEEN_FILES)
	mkdir -p $(dir $@)
	$(HOSTCC) $(SAN_CFLAGS) $(SHEEN_DEFS) -I$(SHEEN_DIR)/Headers -I$(SHEEN_DIR)/Source -c $< -o $@

$(BUILD)/win32_e2e_test_san: win32_e2e_test.c $(WIN32_SRCS) $(WIN32_HDRS) mem_pool.c pe_loader.c pe_page_permissions.c $(HDRS) \
                             $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o \
                             $(TEXT_DIR)/text.c ../desktop/media.c $(BUILD)/atlas.h \
                             $(patsubst $(SHEEN_DIR)/Source/%.c,$(BUILD)/sheenbidi-host-san/%.o,$(addprefix $(SHEEN_DIR)/Source/,$(SHEEN_SRCS))) Makefile | $(BUILD)
	$(CC) $(SAN_CFLAGS) -I. -I$(BUILD) -I$(TEXT_DIR) -I../desktop -I$(SHEEN_DIR)/Headers \
	    win32_e2e_test.c $(WIN32_SRCS) mem_pool.c pe_loader.c pe_page_permissions.c $(TEXT_DIR)/text.c ../desktop/media.c \
	    $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o \
	    $(patsubst $(SHEEN_DIR)/Source/%.c,$(BUILD)/sheenbidi-host-san/%.o,$(addprefix $(SHEEN_DIR)/Source/,$(SHEEN_SRCS))) \
	    $(WIN32_WRAP_LDFLAGS) -o $@

$(SHEEN_FREE_OBJS): $(BUILD)/sheenbidi-free/%.o: $(SHEEN_DIR)/Source/%.c $(SHEEN_FILES) $(wildcard $(TEXT_DIR)/libc/*.h)
	mkdir -p $(dir $@)
	$(CC) $(FREE_CFLAGS) -ffunction-sections -fdata-sections \
	    -nostdinc -isystem $(shell $(CC) -print-file-name=include) -I$(TEXT_DIR)/libc \
	    -I$(SHEEN_DIR)/Headers -I$(SHEEN_DIR)/Source $(SHEEN_DEFS) -c $< -o $@

$(BUILD)/sheenbidi_free.o: $(SHEEN_FREE_OBJS)
	$(LD) -m elf_x86_64 -r --gc-sections $(addprefix -u ,$(SHEEN_USED)) -o $@ $^

$(BUILD)/free_text.o: $(TEXT_DIR)/text.c $(TEXT_DIR)/text.h $(TEXT_DIR)/arabic_forms.h $(TEXT_DIR)/utf8.h $(BUILD)/atlas.h | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I$(BUILD) -I$(SHEEN_DIR)/Headers -c $< -o $@

$(BUILD)/free_media.o: ../desktop/media.c ../desktop/media.h | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/free_win32_dispatch.o: win32_dispatch.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_kernel32_stubs.o: kernel32_stubs.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_kernel32_extra.o: kernel32_extra.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_user32_gdi_bridge.o: user32_gdi_bridge.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_user32_controls.o: user32_controls.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_user32_text.o: user32_text.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_gdi32_draw.o: gdi32_draw.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_crt_more.o: win32_crt_more.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_extra_dlls1.o: win32_extra_dlls1.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_shlwapi.o: win32_shlwapi.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_shell32.o: win32_shell32.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_msvcp60.o: win32_msvcp60.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_media_net.o: win32_media_net.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_msvcrt_stubs.o: msvcrt_stubs.c $(WIN32_HDRS) $(HDRS) | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -c $< -o $@

$(BUILD)/free_win32_e2e_test.o: win32_e2e_test.c $(WIN32_HDRS) $(HDRS) $(BUILD)/atlas.h | $(BUILD)
	$(CC) $(FREE_CFLAGS) -I. -I$(BUILD) -I$(TEXT_DIR) -I../desktop -c $< -o $@

$(BUILD)/free_win32_elf_main.o: win32_elf_main.c | $(BUILD)
	$(CC) $(FREE_CFLAGS) -c $< -o $@

$(BUILD)/win32_elf_entry.o: win32_elf_entry.asm $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe | $(BUILD)
	$(NASM) -f elf64 -Werror -i $(BUILD)/ $< -o $@

WIN32_FREE_OBJS := $(BUILD)/free_mem_pool.o $(BUILD)/free_pe_loader.o $(BUILD)/free_pe_page_permissions.o \
                   $(BUILD)/free_win32_dispatch.o $(BUILD)/free_kernel32_stubs.o \
                   $(BUILD)/free_kernel32_extra.o $(BUILD)/free_user32_gdi_bridge.o \
                   $(BUILD)/free_user32_controls.o $(BUILD)/free_user32_text.o $(BUILD)/free_gdi32_draw.o \
                   $(BUILD)/free_win32_crt_more.o \
                   $(BUILD)/free_win32_extra_dlls1.o $(BUILD)/free_win32_shlwapi.o \
                   $(BUILD)/free_win32_shell32.o $(BUILD)/free_win32_msvcp60.o \
                   $(BUILD)/free_win32_media_net.o \
                   $(BUILD)/free_msvcrt_stubs.o \
                   $(BUILD)/free_win32_e2e_test.o $(BUILD)/free_win32_elf_main.o \
                   $(BUILD)/free_text.o $(BUILD)/free_media.o $(BUILD)/sheenbidi_free.o \
                   $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o

$(BUILD)/test_win32.elf: $(BUILD)/win32_elf_entry.o $(WIN32_FREE_OBJS) linker.ld Makefile
	$(LD) -m elf_x86_64 -nostdlib -static -z noexecstack -z max-page-size=4096 --fatal-warnings \
	    -T linker.ld $(BUILD)/win32_elf_entry.o $(WIN32_FREE_OBJS) -o $@

test-win32-host: $(BUILD)/win32_e2e_test $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe
	$(BUILD)/win32_e2e_test $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe --fb-out $(BUILD)/win32_gui_fb.ppm

test-win32-extra: $(BUILD)/kernel32_extra_test
	$(BUILD)/kernel32_extra_test

# Address and undefined-behaviour checks are always on here: the window code
# is mostly indexing into fixed tables.
$(BUILD)/user32_test: user32_test.c $(WIN32_SRCS) $(WIN32_HDRS) mem_pool.c pe_loader.c pe_page_permissions.c $(HDRS) \
                      $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o Makefile | $(BUILD)
	$(CC) $(SAN_CFLAGS) -I. user32_test.c $(WIN32_SRCS) mem_pool.c pe_loader.c pe_page_permissions.c \
	    $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o $(WIN32_WRAP_LDFLAGS) -o $@

$(BUILD)/win32_dlls_test: win32_dlls_test.c $(WIN32_SRCS) $(WIN32_HDRS) mem_pool.c pe_loader.c pe_page_permissions.c $(HDRS) \
                          $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o Makefile | $(BUILD)
	$(CC) $(SAN_CFLAGS) -D_POSIX_C_SOURCE=200809L -I. win32_dlls_test.c $(WIN32_SRCS) mem_pool.c pe_loader.c pe_page_permissions.c \
	    $(BUILD)/scrub_avx512.o $(BUILD)/win32_trampoline.o $(WIN32_WRAP_LDFLAGS) -o $@

test-win32-dlls: $(BUILD)/win32_dlls_test
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 $(BUILD)/win32_dlls_test

test-user32: $(BUILD)/user32_test
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 $(BUILD)/user32_test

test-win32-san: $(BUILD)/win32_e2e_test_san $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	    $(BUILD)/win32_e2e_test_san $(BUILD)/test_cli.exe $(BUILD)/test_gui.exe $(BUILD)/test_unresolved.exe

test-win32-elf: $(BUILD)/test_win32.elf
	@status=0; timeout 60 $(QEMU) -machine pc,accel=tcg -nic none -kernel $< -serial stdio \
	    -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
	    </dev/null || status=$$?; \
	if [ "$$status" -ne 33 ]; then echo "WIN32_ELF_TEST=FAIL exit=$$status" >&2; exit 1; fi; \
	echo "WIN32_ELF_TEST=PASS exit=33"

$(BUILD)/wasm_gdi_host.wasm: wasm_gdi_host.wat | $(BUILD)
	$(WAT2WASM) $< -o $@

test-win32-wat: $(BUILD)/wasm_gdi_host.wasm wasm_gdi_host_test.wast
	cat wasm_gdi_host.wat wasm_gdi_host_test.wast > $(BUILD)/wasm_gdi_host_test.wast
	$(WAST2JSON) $(BUILD)/wasm_gdi_host_test.wast -o $(BUILD)/wasm_gdi_host_test.json
	$(SPECTEST) $(BUILD)/wasm_gdi_host_test.json
	@echo "WIN32_WAT_TEST=PASS"

sanitize: $(BUILD)/test_pe_loader_san test-win32-san
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 $(BUILD)/test_pe_loader_san

test-host: $(BUILD)/test_pe_loader
	$(BUILD)/test_pe_loader

test-permissions: $(BUILD)/test_pe_page_permissions_san
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 $(BUILD)/test_pe_page_permissions_san

$(FX_BUILD)/%.obj: $(FX_DIR)/%.c Makefile
	mkdir -p $(FX_BUILD)
	$(CLANG) $(FX_CFLAGS) -c $< -o $@

# Import libraries straight from a .def, for the cycle and the built-in host.dll.
$(FX_BUILD)/%.def.lib: $(FX_DIR)/%.def
	mkdir -p $(FX_BUILD)
	$(DLLTOOL) -m i386:x86-64 -d $< -l $@

$(FX_BUILD)/fx_base.dll: $(FX_BUILD)/fx_base.obj $(FX_DIR)/fx_base.def
	$(FX_DLL) /include:_tls_used /def:$(FX_DIR)/fx_base.def /implib:$(FX_BUILD)/fx_base.lib /out:$@ $<

$(FX_BUILD)/fx_mid.dll: $(FX_BUILD)/fx_mid.obj $(FX_DIR)/fx_mid.def $(FX_BUILD)/fx_base.dll
	$(FX_DLL) /def:$(FX_DIR)/fx_mid.def /implib:$(FX_BUILD)/fx_mid.lib /out:$@ $< $(FX_BUILD)/fx_base.lib

$(FX_BUILD)/fx_cyc_a.dll: $(FX_BUILD)/fx_cyc_a.obj $(FX_DIR)/fx_cyc_a.def $(FX_BUILD)/fx_cyc_b.def.lib
	$(FX_DLL) /def:$(FX_DIR)/fx_cyc_a.def /noimplib /out:$@ $< $(FX_BUILD)/fx_cyc_b.def.lib

$(FX_BUILD)/fx_cyc_b.dll: $(FX_BUILD)/fx_cyc_b.obj $(FX_DIR)/fx_cyc_b.def $(FX_BUILD)/fx_cyc_a.def.lib
	$(FX_DLL) /def:$(FX_DIR)/fx_cyc_b.def /noimplib /out:$@ $< $(FX_BUILD)/fx_cyc_a.def.lib

$(FX_BUILD)/fx_fail.dll: $(FX_BUILD)/fx_fail.obj $(FX_DIR)/fx_fail.def
	$(FX_DLL) /def:$(FX_DIR)/fx_fail.def /noimplib /out:$@ $<

$(FX_BUILD)/fx_unwind.dll: $(FX_BUILD)/fx_unwind.obj $(FX_DIR)/fx_unwind.def
	$(FX_DLL) /def:$(FX_DIR)/fx_unwind.def /noimplib /out:$@ $<

$(FX_BUILD)/fx_app.exe: $(FX_BUILD)/fx_app.obj $(FX_BUILD)/fx_mid.dll $(FX_BUILD)/fx_base.dll \
                        $(FX_BUILD)/fx_cyc_a.def.lib $(FX_BUILD)/host.def.lib
	$(FX_LINK) /entry:app_main /subsystem:console /out:$@ $< $(FX_BUILD)/fx_mid.lib \
	    $(FX_BUILD)/fx_base.lib $(FX_BUILD)/fx_cyc_a.def.lib $(FX_BUILD)/host.def.lib

$(BUILD)/unwind_probe.o: unwind_probe.asm | $(BUILD)
	$(NASM) -f elf64 -Werror $< -o $@

$(BUILD)/test_pe_modules: $(MOD_SRCS) $(MOD_HDRS) $(BUILD)/scrub_avx512.o $(BUILD)/unwind_probe.o Makefile | $(BUILD)
	$(CC) $(HOST_CFLAGS) $(MOD_SRCS) $(BUILD)/scrub_avx512.o $(BUILD)/unwind_probe.o -o $@

$(BUILD)/test_pe_modules_san: $(MOD_SRCS) $(MOD_HDRS) $(BUILD)/scrub_avx512.o $(BUILD)/unwind_probe.o Makefile | $(BUILD)
	$(CC) $(SAN_CFLAGS) $(MOD_SRCS) $(BUILD)/scrub_avx512.o $(BUILD)/unwind_probe.o -o $@

test-modules: $(BUILD)/test_pe_modules $(FX_FILES)
	$(BUILD)/test_pe_modules $(FX_BUILD)

test-modules-san: $(BUILD)/test_pe_modules_san $(FX_FILES)
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
	    $(BUILD)/test_pe_modules_san $(FX_BUILD)

test-p1: test-host test-permissions test-modules test-modules-san $(BUILD)/test_pe_loader_san check-freestanding-objdump test-elf test-wat
	ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 $(BUILD)/test_pe_loader_san

test-p2: test-user32 test-win32-dlls test-win32-host test-win32-runner test-win32-san test-win32-extra check-win32-objdump test-win32-elf test-win32-wat

test: test-p1 test-p2

clean:
	rm -rf $(BUILD)
