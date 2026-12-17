# Text layout for the desktop: included by desktop/Makefile, run from hadeed/.
HOSTCC     ?= $(CC)
FT_CFLAGS  ?= -I/usr/include/freetype2
FT_LIBS    ?= -lfreetype
TEXT       := desktop/text
SHEEN      := desktop/third_party/sheenbidi
TEXT_GEN   := $(BUILD)/text
SHEEN_DEFS := -DSB_CONFIG_DISABLE_SCRATCH_MEMORY -DNDEBUG \
              -Dmalloc=text_arena_malloc -Drealloc=text_arena_realloc -Dfree=text_arena_free
# The only entry points the desktop uses; everything else is dropped.
SHEEN_USED := SBAlgorithmCreate SBAlgorithmCreateParagraph SBAlgorithmRelease \
              SBParagraphCreateLine SBParagraphGetLength SBParagraphRelease \
              SBLineGetRunCount SBLineGetRunsPtr SBLineRelease SBMirrorLocatorCreate \
              SBMirrorLocatorLoadLine SBMirrorLocatorGetAgent SBMirrorLocatorMoveNext \
              SBMirrorLocatorRelease
SHEEN_FILES := $(shell find $(SHEEN) -name '*.[ch]')
# One object per upstream source file; SheenBidi.c only serves unity builds.
SHEEN_SRCS := $(patsubst $(SHEEN)/Source/%,%,$(filter-out $(SHEEN)/Source/SheenBidi.c, \
              $(filter $(SHEEN)/Source/%.c,$(SHEEN_FILES))))
SHEEN_OBJS := $(addprefix $(TEXT_GEN)/sheenbidi/,$(SHEEN_SRCS:.c=.o))
SHEEN_HOST_OBJS := $(addprefix $(TEXT_GEN)/sheenbidi-host/,$(SHEEN_SRCS:.c=.o))
SHEEN_INCLUDES := -I$(SHEEN)/Headers -I$(SHEEN)/Source
ATLAS_FONTS := $(wildcard desktop/third_party/fonts/*.ttf)

$(TEXT_GEN)/atlas: $(TEXT)/atlas.c
	mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L $(FT_CFLAGS) $< -o $@ $(FT_LIBS)

$(TEXT_GEN)/atlas.h: $(TEXT_GEN)/atlas $(TEXT)/atlas.spec $(ATLAS_FONTS)
	$(TEXT_GEN)/atlas $(TEXT)/atlas.spec $@ --coverage $(TEXT_GEN)/coverage.tsv

# Vendored code builds under the same warning rules. Its unused functions and
# tables are removed by the relocatable link.
$(SHEEN_OBJS): $(TEXT_GEN)/sheenbidi/%.o: $(SHEEN)/Source/%.c $(SHEEN_FILES) \
               $(wildcard $(TEXT)/libc/*.h)
	mkdir -p $(@D)
	$(CC) $(filter-out -MMD -MP,$(CFLAGS)) -ffunction-sections -fdata-sections \
	    -nostdinc -isystem $(shell $(CC) -print-file-name=include) -I$(TEXT)/libc \
	    $(SHEEN_INCLUDES) $(SHEEN_DEFS) -c $< -o $@

$(TEXT_GEN)/sheenbidi.o: $(SHEEN_OBJS)
	$(LD) -m elf_x86_64 -r --gc-sections $(addprefix -u ,$(SHEEN_USED)) -o $@ $^

$(BUILD)/desktop/text/text.o: $(TEXT)/text.c $(TEXT)/text.h $(TEXT)/arabic_forms.h $(TEXT)/utf8.h
	mkdir -p $(@D)
	$(CC) $(CFLAGS) -I$(TEXT_GEN) -I$(SHEEN)/Headers -c $< -o $@

# The host test compiles the same text.c, hosted, from the same generated data.
$(SHEEN_HOST_OBJS): $(TEXT_GEN)/sheenbidi-host/%.o: $(SHEEN)/Source/%.c $(SHEEN_FILES)
	mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(TEXT_TEST_CFLAGS) \
	    $(SHEEN_DEFS) $(SHEEN_INCLUDES) -c $< -o $@

$(TEXT_GEN)/text_test: $(TEXT)/text_test.c $(TEXT)/text.c $(TEXT)/text.h \
                       $(TEXT_GEN)/atlas.h $(TEXT)/arabic_forms.h $(TEXT)/utf8.h $(SHEEN_HOST_OBJS)
	$(HOSTCC) -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror $(TEXT_TEST_CFLAGS) -I$(TEXT) \
	    -I$(TEXT_GEN) -I$(SHEEN)/Headers $(TEXT)/text_test.c $(TEXT)/text.c \
	    $(SHEEN_HOST_OBJS) -o $@

.PHONY: text-test text-images
text-test: $(TEXT_GEN)/text_test
	$(TEXT_GEN)/text_test $(TEXT)/golden

# Writes every rendered line to $(TEXT_GEN)/images for review. Copy a reviewed
# image into $(TEXT)/golden to accept it; the comparison still runs and reports.
text-images: $(TEXT_GEN)/text_test
	mkdir -p $(TEXT_GEN)/images
	$(TEXT_GEN)/text_test $(TEXT)/golden --write $(TEXT_GEN)/images
