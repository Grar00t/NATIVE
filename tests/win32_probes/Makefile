# Win32 probe programs, built with clang and lld-link from the sources and
# .def files here (no MinGW, no Windows SDK) and run under the Hadeed host
# runner. Each run is reduced to its console output, result and blocker
# lines and compared with the checked-in .expect file.
CLANG    ?= clang
LLD_LINK ?= lld-link
DLLTOOL  ?= llvm-dlltool
OBJDUMP  ?= llvm-objdump

ROOT    := ../..
COMPAT  := $(ROOT)/hadeed/compat
RUNNER  := $(ROOT)/hadeed/build/compat/win32_host_runner
BUILD   ?= $(ROOT)/build/win32_probes

CFLAGS  := -target x86_64-pc-windows-msvc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
           -Wno-dll-attribute-on-redeclaration -ffreestanding -fno-builtin -fno-stack-protector \
           -mno-stack-arg-probe
LINK    := $(LLD_LINK) /nologo /nodefaultlib /machine:x64 /Brepro
DLLS    := msvcrt kernel32 user32 gdi32
LIBS    := $(addprefix $(BUILD)/,$(addsuffix .lib,$(DLLS)))
CONSOLE := hello io scan
GUI     := gui guiex
# Need what the host runner lacks, a FAT32 volume to change (del) and a screen
# to read back (ctl): run by win32-file-boot in hadeed/desktop/Makefile.
BOOTED  := del
BOOTED_GUI := ctl
PROBES  := $(addprefix $(BUILD)/,$(addsuffix .exe,$(CONSOLE) $(GUI)))

# Arguments and stdin each probe runs with.
hello_ARGS  := 7
hello_STDIN := line-in
io_STDIN    := line-in
scan_STDIN  := 12 30 word

.PHONY: all test check-imports clean
all: $(PROBES)

$(BUILD):
	mkdir -p $@

$(BUILD)/%.lib: %.def | $(BUILD)
	$(DLLTOOL) -m i386:x86-64 -d $< -l $@

$(BUILD)/%.obj: %.c probe_win32.h Makefile | $(BUILD)
	$(CLANG) $(CFLAGS) -c $< -o $@

$(BUILD)/probe_crt_gui.obj: probe_crt.c probe_win32.h Makefile | $(BUILD)
	$(CLANG) $(CFLAGS) -DPROBE_GUI -c $< -o $@

$(addprefix $(BUILD)/,$(addsuffix .exe,$(CONSOLE) $(BOOTED))): $(BUILD)/%.exe: $(BUILD)/%.obj $(BUILD)/probe_crt.obj $(LIBS)
	$(LINK) /entry:mainCRTStartup /subsystem:console /out:$@ $< $(BUILD)/probe_crt.obj $(LIBS)

$(addprefix $(BUILD)/,$(addsuffix .exe,$(GUI) $(BOOTED_GUI))): $(BUILD)/%.exe: $(BUILD)/%.obj $(BUILD)/probe_crt_gui.obj $(LIBS)
	$(LINK) /entry:WinMainCRTStartup /subsystem:windows /out:$@ $< $(BUILD)/probe_crt_gui.obj $(LIBS)

$(RUNNER): FORCE
	$(MAKE) -C $(COMPAT) ../build/compat/win32_host_runner

FORCE:

check-imports: $(PROBES) $(addprefix $(BUILD)/,$(addsuffix .exe,$(BOOTED) $(BOOTED_GUI)))
	OBJDUMP=$(OBJDUMP) sh check-imports.sh $(COMPAT) $^

# The runner's report less the lines that vary from run to run (paths, load
# addresses, sizes) and the per-import listing.
RUNS := $(addprefix run-,$(CONSOLE) $(GUI))
.PHONY: $(RUNS)
$(RUNS): run-%: $(BUILD)/%.exe $(RUNNER)
	@printf '%s\n' '$($*_STDIN)' | $(RUNNER) --timeout-ms 5000 $(BUILD)/$*.exe $($*_ARGS) \
	    > $(BUILD)/$*.log 2>&1 || true
	@awk '/^STDOUT_BEGIN/,/^STDERR_END/ { print; next } \
	      /^IMPORT_SUMMARY|^RESULT|^BLOCKER/ { print }' $(BUILD)/$*.log \
	    | sed 's/ slot_cap=.*//' > $(BUILD)/$*.actual
	@if diff -u $*.expect $(BUILD)/$*.actual; then echo "WIN32_PROBE_$*=PASS"; \
	 else echo "WIN32_PROBE_$*=FAIL report=$(BUILD)/$*.log" >&2; exit 1; fi

test: check-imports
	@$(MAKE) --no-print-directory $(RUNS)
	@echo "WIN32_PROBES_TEST=PASS probes=$(words $(PROBES))"

clean:
	rm -rf $(BUILD)
