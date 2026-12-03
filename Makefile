#=============================================================================
# Makefile - 16-Bit OMF object/library manipulation library & tools (Unix)
#=============================================================================

# --- User-configurable build options ---
CXX     ?= c++
AR      ?= ar
INSTALL ?= install
BUILD   ?= RELEASE
SAN     ?= 0
PCH     ?= 1

# --- Installation directories ---
DESTDIR     ?=
PREFIX      ?= /usr/local
BINDIR      ?= $(PREFIX)/bin
LIBDIR      ?= $(PREFIX)/lib
MANDIR      ?= $(PREFIX)/share/man
INCLUDEDIR  ?= $(PREFIX)/include
ZSHCOMPDIR  ?= $(PREFIX)/share/zsh/site-functions
BASHCOMPDIR ?= $(PREFIX)/share/bash-completion/completions

# --- Local build directories ---
SRC_DIR      = src
INC_DIR      = include
BUILD_OBJDIR = obj
BUILD_LIBDIR = lib
BUILD_BINDIR = bin

# --- Debian packaging variables ---
DEB_SOURCE        = $(shell dpkg-parsechangelog -S Source)
DEB_UPSTREAM_VER  = $(shell dpkg-parsechangelog -S Version | sed 's/^[0-9]*://; s/-[^-]*$$//')
ORIG_TAR          = ../$(DEB_SOURCE)_$(DEB_UPSTREAM_VER).orig.tar.xz
DEB_BUILD_FLAGS  ?= -F --no-sign

# --- 1. Base compiler & archiver flags ---
CXXFLAGS_BASE = -std=gnu++20 -Wall -Wextra -fPIC -MMD -MP -I$(INC_DIR)
LDFLAGS_BASE  =
ARFLAGS       = rcs

# --- 2. Map build configuration (RELEASE vs DEBUG) ---
ifeq ($(BUILD),RELEASE)
	CXXFLAGS_BUILD = -O2 -DNDEBUG
	BCODE          = rel
	LDFLAGS_BUILD  =
else ifeq ($(BUILD),DEBUG)
	CXXFLAGS_BUILD = -O0 -g3 -DDEBUG
	BCODE          = dbg
	LDFLAGS_BUILD  =
else
	$(error Invalid BUILD="$(BUILD)". Choose RELEASE or DEBUG)
endif

# --- 3. Optional address/undefined-behavior sanitizers (SAN=1) ---
ifeq ($(SAN),1)
	SAN_FLAGS = -fsanitize=address,undefined -fno-omit-frame-pointer
else ifeq ($(SAN),0)
	SAN_FLAGS =
else
	$(error Invalid SAN="$(SAN)". Choose 0 or 1)
endif

CXXFLAGS := $(CXXFLAGS_BASE) $(CXXFLAGS_BUILD) $(SAN_FLAGS) $(CXXFLAGS)
LDFLAGS  := $(LDFLAGS_BASE) $(LDFLAGS_BUILD) $(SAN_FLAGS) $(LDFLAGS)

# --- 3b. Compiler detection, build config stamp, & precompiled header (GCC .gch / Clang .pch) ---
IS_CLANG := $(findstring clang,$(shell $(CXX) --version 2>/dev/null))
ifneq ($(IS_CLANG),)
	CCODE = clang
else
	CCODE = gcc
endif

CFG_STAMP = $(CCODE)_$(BCODE)_s$(SAN)
CFG_FILE  = $(BUILD_OBJDIR)/$(CFG_STAMP).cfg

ifeq ($(PCH),1)
	PCH_SRC  = $(SRC_DIR)/OmfPch.h
	PCH_STEM = $(BUILD_OBJDIR)/OmfPch_$(CFG_STAMP).h
ifneq ($(IS_CLANG),)
	PCH_OUT  = $(PCH_STEM).pch
	PCH_USE  = -include-pch $(PCH_OUT)
else
	PCH_OUT  = $(PCH_STEM).gch
	PCH_USE  = -include $(PCH_STEM) -Winvalid-pch
endif
	PCH_DEP  = $(PCH_OUT).d
else ifeq ($(PCH),0)
	PCH_OUT  =
	PCH_USE  =
	PCH_DEP  =
else
	$(error Invalid PCH="$(PCH)". Choose 0 or 1)
endif

# --- 4. Targets & object files ---
SOVERSION   = 1
VERSION     = 1.1.2

LIB_STATIC  = $(BUILD_LIBDIR)/libomf.a
LIB_SHARED  = $(BUILD_LIBDIR)/libomf.so.$(VERSION)
LIB_TARGETS = $(LIB_STATIC) $(LIB_SHARED)
LIB_OBJS    = $(BUILD_OBJDIR)/OmfFile.o $(BUILD_OBJDIR)/OmfDemangle.o $(BUILD_OBJDIR)/OmfCodePage.o
CLI_OBJ     = $(BUILD_OBJDIR)/OmfCli.o

HEADERS     = $(INC_DIR)/omf/Omf.h $(INC_DIR)/omf/OmfCodePage.h $(INC_DIR)/omf/OmfDemangle.h

MAN1_PAGES  = man/omfcatalog.1 man/omfdump.1 man/omfexplode.1 man/omfrename.1

BIN_TARGETS = $(BUILD_BINDIR)/omfcatalog $(BUILD_BINDIR)/omfdump $(BUILD_BINDIR)/omfexplode $(BUILD_BINDIR)/omfrename
ALL_OBJS    = $(LIB_OBJS) $(CLI_OBJ) $(BUILD_OBJDIR)/OmfCatalog.o $(BUILD_OBJDIR)/OmfDump.o $(BUILD_OBJDIR)/OmfExplode.o $(BUILD_OBJDIR)/OmfRename.o
DEPS        = $(ALL_OBJS:.o=.d) $(PCH_DEP)

ZSH_COMPS  := shell/zsh-completion/_omfcatalog shell/zsh-completion/_omfdump shell/zsh-completion/_omfexplode shell/zsh-completion/_omfrename
BASH_COMPS := shell/bash-completion/omfcatalog shell/bash-completion/omfdump shell/bash-completion/omfexplode shell/bash-completion/omfrename

# --- 5. Build rules ---
all: info dirs $(LIB_TARGETS) $(BIN_TARGETS)

info:
	@echo "Building 16-bit OMF library & tools"
	@echo "Compiler:   $(CXX) ($(CCODE))"
	@echo "Build mode: $(BUILD) (SAN=$(SAN), PCH=$(PCH))"

dirs: $(BUILD_OBJDIR) $(BUILD_LIBDIR) $(BUILD_BINDIR)

$(BUILD_OBJDIR) $(BUILD_LIBDIR) $(BUILD_BINDIR):
	@mkdir -p $@

$(CFG_FILE): | $(BUILD_OBJDIR)
	@rm -f $(BUILD_OBJDIR)/*.o $(BUILD_OBJDIR)/*.d $(BUILD_OBJDIR)/*.gch $(BUILD_OBJDIR)/*.pch $(BUILD_OBJDIR)/*.cfg
	@printf '%s\n' '$(CXX) $(CPPFLAGS) $(CXXFLAGS)' > $@

ifneq ($(PCH_OUT),)
$(PCH_OUT): $(PCH_SRC) $(CFG_FILE) | $(BUILD_OBJDIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -MF $(PCH_DEP) -MT $@ -x c++-header -o $@ $<
endif

$(LIB_STATIC): $(LIB_OBJS) | $(BUILD_LIBDIR)
	$(AR) $(ARFLAGS) $@ $^

$(LIB_SHARED): $(LIB_OBJS) | $(BUILD_LIBDIR)
	$(CXX) $(LDFLAGS) -shared -Wl,-soname,libomf.so.$(SOVERSION) -o $@ $^
	ln -sf libomf.so.$(VERSION) $(BUILD_LIBDIR)/libomf.so.$(SOVERSION)
	ln -sf libomf.so.$(SOVERSION) $(BUILD_LIBDIR)/libomf.so

$(BUILD_BINDIR)/omfcatalog: $(BUILD_OBJDIR)/OmfCatalog.o $(CLI_OBJ) $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $(BUILD_OBJDIR)/OmfCatalog.o $(CLI_OBJ) -L$(BUILD_LIBDIR) -lomf

$(BUILD_BINDIR)/omfdump: $(BUILD_OBJDIR)/OmfDump.o $(CLI_OBJ) $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $(BUILD_OBJDIR)/OmfDump.o $(CLI_OBJ) -L$(BUILD_LIBDIR) -lomf

$(BUILD_BINDIR)/omfexplode: $(BUILD_OBJDIR)/OmfExplode.o $(CLI_OBJ) $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $(BUILD_OBJDIR)/OmfExplode.o $(CLI_OBJ) -L$(BUILD_LIBDIR) -lomf

$(BUILD_BINDIR)/omfrename: $(BUILD_OBJDIR)/OmfRename.o $(CLI_OBJ) $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $(BUILD_OBJDIR)/OmfRename.o $(CLI_OBJ) -L$(BUILD_LIBDIR) -lomf

$(BUILD_OBJDIR)/%.o: $(SRC_DIR)/%.cpp $(CFG_FILE) $(PCH_OUT) | $(BUILD_OBJDIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(PCH_USE) -c -o $@ $<

# --- 6. Install & clean rules ---
install: all
	$(INSTALL) -d $(DESTDIR)$(LIBDIR)/pkgconfig
	$(INSTALL) -d $(DESTDIR)$(BINDIR)
	$(INSTALL) -d $(DESTDIR)$(INCLUDEDIR)/omf
	$(INSTALL) -m 755 $(LIB_SHARED) $(DESTDIR)$(LIBDIR)/
	ln -sf libomf.so.$(VERSION) $(DESTDIR)$(LIBDIR)/libomf.so.$(SOVERSION)
	ln -sf libomf.so.$(SOVERSION) $(DESTDIR)$(LIBDIR)/libomf.so
	$(INSTALL) -m 644 $(LIB_STATIC) $(DESTDIR)$(LIBDIR)/
	$(INSTALL) -m 644 $(HEADERS) $(DESTDIR)$(INCLUDEDIR)/omf/
	$(INSTALL) -d $(DESTDIR)$(MANDIR)/man1
	$(INSTALL) -m 644 $(MAN1_PAGES) $(DESTDIR)$(MANDIR)/man1/
	$(INSTALL) -m 755 $(BIN_TARGETS) $(DESTDIR)$(BINDIR)/
	$(INSTALL) -d $(DESTDIR)$(ZSHCOMPDIR)
	$(INSTALL) -m 644 $(ZSH_COMPS) $(DESTDIR)$(ZSHCOMPDIR)/
	$(INSTALL) -d $(DESTDIR)$(BASHCOMPDIR)
	$(INSTALL) -m 644 $(BASH_COMPS) $(DESTDIR)$(BASHCOMPDIR)/
	sed -e 's|@LIBDIR@|$(LIBDIR)|g' \
	    -e 's|@INCLUDEDIR@|$(INCLUDEDIR)|g' \
	    -e 's|@VERSION@|$(VERSION)|g' \
	    libomf.pc.in > $(DESTDIR)$(LIBDIR)/pkgconfig/libomf.pc
	chmod 644 $(DESTDIR)$(LIBDIR)/pkgconfig/libomf.pc

clean:
	rm -f $(BUILD_OBJDIR)/*.o $(BUILD_OBJDIR)/*.d $(BUILD_OBJDIR)/*.gch $(BUILD_OBJDIR)/*.pch $(BUILD_OBJDIR)/*.cfg 2>/dev/null || true
	rm -f $(BUILD_LIBDIR)/*.a $(BUILD_LIBDIR)/*.so $(BUILD_LIBDIR)/*.so.* 2>/dev/null || true
	rm -f $(BIN_TARGETS) 2>/dev/null || true
	rmdir $(BUILD_OBJDIR) $(BUILD_LIBDIR) $(BUILD_BINDIR) 2>/dev/null || true

# --- 7. Debian packaging rules ---

orig: $(ORIG_TAR)
$(ORIG_TAR):
	git archive --format=tar --prefix=$(DEB_SOURCE)-$(DEB_UPSTREAM_VER)/ HEAD | xz -T0 > $@
	@echo "Created $@"

deb: orig
	dpkg-buildpackage $(DEB_BUILD_FLAGS)

-include $(DEPS)

.PHONY: all info dirs install clean orig deb
