# makefile for smolvfs

# Pin the default goal.  The `.config-stamp: FORCE` rule and the `FORCE:`
# rule below come before the `all` rule, and make would otherwise pick
# the first non-dotted target it sees as the default goal.  That is
# `FORCE`, so a bare `make` built nothing and reported "Nothing to be
# done for 'FORCE'" instead of building all.
.DEFAULT_GOAL := all

OBJCOPY ?= objcopy
STRIP ?= strip
RM ?= rm -f

# A split-debug smolvfs (a stripped binary beside a .debug file, linked
# back with a GNU debuglink) is a binutils feature.  macOS ships neither
# objcopy nor the debuglink format, so split the binary where objcopy is
# present and build it whole where it is absent.
HAVE_OBJCOPY := $(shell command -v $(OBJCOPY) 2>/dev/null)
CFLAGS := -Wall -Wextra -g -Og -fno-omit-frame-pointer

# Feature-test macros.  cas.c and cas-tree.c use flock(2)/LOCK_EX from
# <sys/file.h>, which are BSD extensions.  Under a strict -std=c99 the C
# library headers hide them, so a consumer building the vendored sources
# with -std=c99 sees "implicit function declaration of flock" and
# "undeclared identifier LOCK_EX" even though <sys/file.h> is included.
# This is most visible on macOS.  _DARWIN_C_SOURCE unhides the BSD names
# on Apple platforms; _DEFAULT_SOURCE does the same on glibc.  Each macro
# is ignored on the platform it does not apply to, so defining both is
# safe everywhere.
CPPFLAGS := -D_DARWIN_C_SOURCE -D_DEFAULT_SOURCE
# CPPFLAGS += -DNDEBUG
SRCS := sample_main.c
OBJS := $(SRCS:.c=.o)
DEPS := $(SRCS:.c=.dep)
LIB := libvfs.a
LIBSRCS := vfs.c cas.c cas-codec.c cas-tree.c cas-gc.c cas-pack.c cas-omap.c vfs-snap.c cas-sign.c cas-topic.c cas-imageset.c cas-tar.c cas-layer.c cas-sync.c cas-oci.c
LIBOBJS := $(LIBSRCS:.c=.o)
DEPS += $(LIBSRCS:.c=.dep)

# Optional bundled DEFLATE codec (miniz).  Build with MINIZ=1 to
# vendor third_party/miniz.{c,h} and register the 'Z' codec.
ifdef MINIZ
CPPFLAGS += -DCAS_WITH_MINIZ -DMINIZ_NO_STDIO
MINIZ_OBJS := cas-codec-miniz.o third_party/miniz.o
endif

# Optional zstd codec.  Build with ZSTD=1 to register the 'S' codec
# via the system libzstd.  No copy is vendored: zstd is large and
# usually already installed.  Override the shared library with
# ZSTD_LIBS= if it is not the default -lzstd.
ifdef ZSTD
CPPFLAGS += -DCAS_WITH_ZSTD
ZSTD_OBJS := cas-codec-zstd.o
ZSTD_LIBS ?= -lzstd
LDLIBS += $(ZSTD_LIBS)
endif

# Tool sources build to .o and so need the same clean and dependency
# tracking the library gets.  Without the .dep here, a change to
# version.h left a stale castool.o reporting the previous release.
TOOL_SRCS := castool.c
TOOL_OBJS := $(TOOL_SRCS:.c=.o)
DEPS += $(TOOL_SRCS:.c=.dep)

# Optional bundled signature backend (monocypher).  Build with
# MONOCYPHER=1 to compile the EdDSA-BLAKE2b signer used by cas-sign.
# Without it, cas-sign parses records but reports CAS_SIGN_ENOBACKEND
# rather than verifying them.
ifdef MONOCYPHER
CPPFLAGS += -DCAS_WITH_MONOCYPHER
SIGN_OBJS := cas-sign-monocypher.o third_party/monocypher.o
endif

TEST_SRCS = test_cas.c test_cas_codec.c test_vfs.c test_cas_tree.c test_cas_pack.c test_cas_omap.c test_vfs_snap.c test_cas_sign.c test_cas_topic.c test_cas_imageset.c test_cas_tar.c test_cas_layer.c test_cas_sync.c test_cas_oci.c
TEST_BINS = $(TEST_SRCS:.c=)
TEST_OBJS = $(TEST_SRCS:.c=.o)
DEPS += $(TEST_SRCS:.c=.dep)
compile.c = $(CC) -c -o $@ -MMD -MF $(@:.o=.dep) $(CFLAGS) $(CPPFLAGS) $<

# Configuration stamp.
#
# make tracks files, not flags, so `make MONOCYPHER=1` after a plain
# build relinked stale objects and the feature quietly was not there.
# The same held for MINIZ, and for switching optimisation or
# sanitizers.  Recording the configuration in a file every object
# depends on turns a flag change into an ordinary out-of-date file.
#
# The recipe runs every build, but cmp means the stamp's timestamp only
# moves when the configuration actually changed, so a no-op build stays
# a no-op instead of rebuilding the world.
CONFIG_SIG := MINIZ=$(if $(MINIZ),1,0) ZSTD=$(if $(ZSTD),1,0) \
              MONOCYPHER=$(if $(MONOCYPHER),1,0) \
              CC=$(CC) CFLAGS=$(CFLAGS) CPPFLAGS=$(CPPFLAGS)

.config-stamp: FORCE
	@printf '%s\n' "$(CONFIG_SIG)" > $@.tmp
	@cmp -s $@.tmp $@ || mv $@.tmp $@
	@$(RM) $@.tmp

FORCE:

ALL_OBJS := $(OBJS) $(LIBOBJS) $(TOOL_OBJS) $(TEST_OBJS) \
            cas-codec-miniz.o third_party/miniz.o cas-codec-zstd.o \
            cas-sign-monocypher.o third_party/monocypher.o

$(ALL_OBJS): .config-stamp

## Default target.  cas-fetch is deliberately absent: it needs libcurl,
## which not every build host has.  Build it explicitly, or run CI, which
## does.
all: smolvfs castool $(LIB)

smolvfs: $(OBJS) $(LIB) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -lm
ifneq ($(HAVE_OBJCOPY),)
	$(OBJCOPY) --only-keep-debug $@ $@.debug
	$(STRIP) --strip-debug --strip-unneeded $@
	$(OBJCOPY) --add-gnu-debuglink=$@.debug $@
endif
castool: castool.o cas-topic.o cas-sign.o cas-tree.o cas-gc.o cas-pack.o cas.o cas-codec.o cas-imageset.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
# Reference incremental HTTP downloader (examples/).  Needs libcurl-dev;
# build with MINIZ=1 for compressed depots.  Not built by default.
CURL_LIBS ?= -lcurl
# Compiled straight from source, so nothing else ties it to the config
# stamp; it is listed here and filtered back out of the link line, which
# is what $^ would otherwise hand to the linker.
cas-fetch: examples/cas-fetch.c cas.o cas-tree.o cas-pack.o cas-codec.o cas-imageset.o $(MINIZ_OBJS) $(ZSTD_OBJS) .config-stamp
	$(CC) -o $@ $(CFLAGS) $(CPPFLAGS) -I. $(LDFLAGS) \
	  $(filter-out .config-stamp,$^) $(CURL_LIBS) $(LDLIBS)
# Reference depot-to-depot pull over a pack (examples/).  No extra
# dependency; compiled straight from source like cas-fetch, and not built
# by default.
cas-sync-pull: examples/cas-sync-pull.c cas-sync.o cas-layer.o cas-tree.o cas-gc.o cas-pack.o cas.o cas-codec.o cas-imageset.o cas-sign.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS) .config-stamp
	$(CC) -o $@ $(CFLAGS) $(CPPFLAGS) -I. $(LDFLAGS) \
	  $(filter-out .config-stamp,$^) $(LDLIBS)
test_cas: test_cas.o cas-pack.o cas.o cas-codec.o $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_vfs: test_vfs.o vfs.o
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -lm
test_cas_tree: test_cas_tree.o cas-tree.o cas-gc.o cas-pack.o cas.o cas-codec.o cas-imageset.o cas-sign.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_vfs_snap: test_vfs_snap.o vfs-snap.o vfs.o cas-tree.o cas-pack.o cas.o cas-codec.o cas-imageset.o $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -lm
$(LIB) : $(LIBOBJS)
	$(AR) $(ARFLAGS) $@ $^
vfs.o : vfs.c
	$(compile.c)
cas.o : cas.c
	$(compile.c)
cas-codec.o : cas-codec.c
	$(compile.c)
cas-codec-miniz.o : cas-codec-miniz.c
	$(compile.c)
cas-codec-zstd.o : cas-codec-zstd.c
	$(compile.c)
cas-sign-monocypher.o : cas-sign-monocypher.c
	$(compile.c)
third_party/monocypher.o : third_party/monocypher.c
	$(compile.c)
test_cas_sign: test_cas_sign.o cas-sign.o cas-pack.o cas.o cas-codec.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_cas_topic: test_cas_topic.o cas-topic.o cas-sign.o cas-tree.o cas-pack.o cas.o cas-codec.o cas-imageset.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
third_party/miniz.o : third_party/miniz.c
	$(CC) -c -o $@ -MMD -MF $(@:.o=.dep) -O2 $(CPPFLAGS) $<
test_cas_codec: test_cas_codec.o cas-codec.o $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_cas_codec.o : test_cas_codec.c
	$(compile.c)
sample_main.o : sample_main.c
	$(compile.c)
test_cas.o : test_cas.c
	$(compile.c)
cas-tree.o : cas-tree.c
	$(compile.c)
cas-gc.o : cas-gc.c
	$(compile.c)
cas-imageset.o : cas-imageset.c
	$(compile.c)
test_cas_imageset: test_cas_imageset.o cas-imageset.o cas-pack.o cas.o cas-codec.o $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_cas_imageset.o : test_cas_imageset.c
	$(compile.c)
test_cas_tree.o : test_cas_tree.c
	$(compile.c)
test_vfs.o : test_vfs.c
	$(compile.c)
vfs-snap.o : vfs-snap.c
	$(compile.c)
test_vfs_snap.o : test_vfs_snap.c
	$(compile.c)
cas-pack.o : cas-pack.c
	$(compile.c)
test_cas_pack: test_cas_pack.o cas-pack.o cas.o cas-codec.o $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_cas_pack.o : test_cas_pack.c
	$(compile.c)
test_cas_omap: test_cas_omap.o cas-omap.o cas-pack.o cas.o cas-codec.o $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
test_cas_omap.o : test_cas_omap.c
	$(compile.c)
cas-omap.o : cas-omap.c
	$(compile.c)
cas-tar.o : cas-tar.c
	$(compile.c)
test_cas_tar.o : test_cas_tar.c
	$(compile.c)
test_cas_tar: test_cas_tar.o cas-tar.o
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
cas-layer.o : cas-layer.c
	$(compile.c)
test_cas_layer.o : test_cas_layer.c
	$(compile.c)
test_cas_layer: test_cas_layer.o cas-layer.o cas-tree.o cas-gc.o cas-pack.o cas.o cas-codec.o cas-imageset.o cas-sign.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
cas-sync.o : cas-sync.c
	$(compile.c)
test_cas_sync.o : test_cas_sync.c
	$(compile.c)
test_cas_sync: test_cas_sync.o cas-sync.o cas-layer.o cas-tree.o cas-gc.o cas-pack.o cas.o cas-codec.o cas-imageset.o cas-sign.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
cas-oci.o : cas-oci.c
	$(compile.c)
test_cas_oci.o : test_cas_oci.c
	$(compile.c)
test_cas_oci: test_cas_oci.o cas-oci.o cas-tar.o cas-layer.o cas-tree.o cas-gc.o cas-pack.o cas.o cas-codec.o cas-imageset.o cas-sign.o $(SIGN_OBJS) $(MINIZ_OBJS) $(ZSTD_OBJS)
	$(CC) -o $@ $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS)
castool.o : castool.c
	$(compile.c)
# Print the library version from version.h (the single source of truth).
# CI compares this to the pushed v* tag; a future vendoring script can
# stamp it into the copied tree.
version:
	@printf '%s.%s.%s\n' \
	  "$$(sed -n 's/^#define SMOLVFS_VERSION_MAJOR[[:space:]]*//p' version.h)" \
	  "$$(sed -n 's/^#define SMOLVFS_VERSION_MINOR[[:space:]]*//p' version.h)" \
	  "$$(sed -n 's/^#define SMOLVFS_VERSION_PATCH[[:space:]]*//p' version.h)"
clean:
	$(RM) $(OBJS) $(TEST_OBJS) $(LIBOBJS) $(TOOL_OBJS) cas-codec-miniz.o third_party/miniz.o \
	  cas-codec-zstd.o cas-sign-monocypher.o third_party/monocypher.o .config-stamp .config-stamp.tmp
clean-all: clean
	$(RM) smolvfs smolvfs.debug castool cas-fetch cas-sync-pull libvfs.a $(TEST_BINS) $(DEPS) third_party/miniz.dep third_party/monocypher.dep
test: $(TEST_BINS) castool
	./test.sh
smoke: $(TEST_BINS) castool
	./test.sh
run: smolvfs
	./smolvfs
## Build everything under gcc's static analyzer.  Expected to be clean;
## the known false positives are suppressed at their sites (cas-omap.c and
## the in-memory tar builders in test_cas_tar.c and test_cas_oci.c), each
## with a comment saying why.
##
## Run at -O0 as well as -O1.  The analyzer sees a different program at
## each level, because inlining and folding change what it can prove, so
## a level we skip is a level whose warnings we never see.  Two reports
## reached us from a downstream vendor that only appear at -O0, which is
## why both levels are built here now.  Override CC to try another
## compiler; analyzer coverage grows with each gcc release, so a newer
## one finds things this one does not:
##
##     make analyze CC=gcc-14
##
## Clean under gcc 13.  gcc 14 adds four reports, all triaged as false
## positives and all left standing rather than papered over, since the
## code they point at is already the clear way to write it:
##
##   cas-tree.c:197   leak of 'p'.  Reported at the `if (!p)` test, two
##                    lines before the store to dir->entries that keeps
##                    it.  Only appears down a 120-event call chain, so
##                    it is the analyzer giving up rather than a real
##                    path through the code.
##   cas-tree.c:1822  dir.count uninitialized.  cas_tree_load returns
##                    CAS_OK only via tree_text_load or htree_parse_dir,
##                    and both call cas_tree_dir_init before any such
##                    return.  Goes away when the analyzer is given a
##                    larger node budget.
##   castool.c:60     leak in arglist_add.  realloc moves an array of
##                    strdup'd pointers, and the analyzer loses track of
##                    the pointers stored inside the moved region.
##   test_cas_tree.c  out-of-bounds write of cf.len - 8 bytes into a
##                    cf.len + 74 byte buffer, with cf.len > 8 checked
##                    just above.  Relating the two symbolic lengths is
##                    beyond it.
##
## Raising --param analyzer-max-enodes-per-program-point also produces a
## double-free at cas-tree.c:82.  That one is wrong about C rather than
## merely imprecise: it takes realloc's free-the-old-buffer edge together
## with its return-NULL edge, and a failed realloc frees nothing.
analyze: clean-all
	@for opt in 0 1; do \
	    echo "=== analyze: -O$$opt ($(CC)) ==="; \
	    $(MAKE) --no-print-directory clean >/dev/null; \
	    $(MAKE) --no-print-directory \
	        CFLAGS="-Wall -Wextra -O$$opt -fanalyzer" \
	        $(TEST_BINS) castool cas-fetch cas-sync-pull || exit 1; \
	done

## Build everything with the address and undefined-behaviour sanitizers
## and run the suite under them.
sanitize: clean-all
	$(MAKE) CFLAGS="-Wall -Wextra -g -O1 -fsanitize=address,undefined \
	    -fno-omit-frame-pointer" test

coverage: clean-all coverage-clean
	$(MAKE) CFLAGS="$(CFLAGS) --coverage" test
	lcov --capture --directory . --output-file coverage.info
	lcov --remove coverage.info '/usr/*' --output-file coverage.info
	genhtml coverage.info --output-directory coverage-html

coverage-clean:
	$(RM) -r coverage-html coverage.info *.gcda *.gcno

.PHONY: all clean clean-all test smoke run coverage coverage-clean version \
	analyze sanitize FORCE
-include $(DEPS)
