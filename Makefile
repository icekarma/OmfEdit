#=============================================================================
# Makefile - 16-Bit OMF object/library manipulation library & tools (Unix)
#=============================================================================

# --- User-configurable build options ---
CXX     ?= c++
AR      ?= ar
INSTALL ?= install
BUILD   ?= RELEASE
SAN     ?= 0

# --- Installation directories ---
DESTDIR    ?=
PREFIX     ?= /usr/local
BINDIR     ?= $(PREFIX)/bin
LIBDIR     ?= $(PREFIX)/lib
MANDIR     ?= $(PREFIX)/share/man
INCLUDEDIR ?= $(PREFIX)/include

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
	LDFLAGS_BUILD  =
else ifeq ($(BUILD),DEBUG)
	CXXFLAGS_BUILD = -O0 -g3 -DDEBUG
	LDFLAGS_BUILD  =
else
	$(error Invalid BUILD="$(BUILD)". Choose RELEASE or DEBUG)
endif

# --- 3. Optional address/undefined-behavior sanitizers (SAN=1) ---
ifeq ($(SAN),1)
	SAN_FLAGS = -fsanitize=address,undefined -fno-omit-frame-pointer
else
	SAN_FLAGS =
endif

CXXFLAGS := $(CXXFLAGS_BASE) $(CXXFLAGS_BUILD) $(SAN_FLAGS) $(CXXFLAGS)
LDFLAGS  := $(LDFLAGS_BASE) $(LDFLAGS_BUILD) $(SAN_FLAGS) $(LDFLAGS)

# --- 4. Targets & object files ---
SOVERSION   = 1
VERSION     = 1.0.0

LIB_STATIC  = $(BUILD_LIBDIR)/libomf.a
LIB_SHARED  = $(BUILD_LIBDIR)/libomf.so.$(VERSION)
LIB_TARGETS = $(LIB_STATIC) $(LIB_SHARED)
LIB_OBJS    = $(BUILD_OBJDIR)/OmfFile.o $(BUILD_OBJDIR)/OmfDemangle.o

HEADERS     = $(INC_DIR)/omf/Omf.h $(INC_DIR)/omf/OmfDemangle.h

MAN1_PAGES  = man/omfcatalog.1 man/omfdump.1 man/omfexplode.1 man/omfrename.1

BIN_TARGETS = $(BUILD_BINDIR)/omfcatalog $(BUILD_BINDIR)/omfdump $(BUILD_BINDIR)/omfexplode $(BUILD_BINDIR)/omfrename
ALL_OBJS    = $(LIB_OBJS) $(BUILD_OBJDIR)/OmfCatalog.o $(BUILD_OBJDIR)/OmfDump.o $(BUILD_OBJDIR)/OmfExplode.o $(BUILD_OBJDIR)/OmfRename.o
DEPS        = $(ALL_OBJS:.o=.d)

# --- 5. Build rules ---
all: info dirs $(LIB_TARGETS) $(BIN_TARGETS)

info:
	@echo "Building 16-bit OMF library & tools"
	@echo "Compiler:   $(CXX)"
	@echo "Build mode: $(BUILD)"

dirs: $(BUILD_OBJDIR) $(BUILD_LIBDIR) $(BUILD_BINDIR)

$(BUILD_OBJDIR) $(BUILD_LIBDIR) $(BUILD_BINDIR):
	@mkdir -p $@

$(LIB_STATIC): $(LIB_OBJS) | $(BUILD_LIBDIR)
	$(AR) $(ARFLAGS) $@ $^

$(LIB_SHARED): $(LIB_OBJS) | $(BUILD_LIBDIR)
	$(CXX) $(LDFLAGS) -shared -Wl,-soname,libomf.so.$(SOVERSION) -o $@ $^
	ln -sf libomf.so.$(VERSION) $(BUILD_LIBDIR)/libomf.so.$(SOVERSION)
	ln -sf libomf.so.$(SOVERSION) $(BUILD_LIBDIR)/libomf.so

$(BUILD_BINDIR)/omfcatalog: $(BUILD_OBJDIR)/OmfCatalog.o $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $< -L$(BUILD_LIBDIR) -lomf

$(BUILD_BINDIR)/omfdump: $(BUILD_OBJDIR)/OmfDump.o $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $< -L$(BUILD_LIBDIR) -lomf

$(BUILD_BINDIR)/omfexplode: $(BUILD_OBJDIR)/OmfExplode.o $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $< -L$(BUILD_LIBDIR) -lomf

$(BUILD_BINDIR)/omfrename: $(BUILD_OBJDIR)/OmfRename.o $(LIB_SHARED) | $(BUILD_BINDIR)
	$(CXX) $(LDFLAGS) -o $@ $< -L$(BUILD_LIBDIR) -lomf

$(BUILD_OBJDIR)/%.o: $(SRC_DIR)/%.cpp | $(BUILD_OBJDIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c -o $@ $<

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
	sed -e 's|@LIBDIR@|$(LIBDIR)|g' \
	    -e 's|@INCLUDEDIR@|$(INCLUDEDIR)|g' \
	    -e 's|@VERSION@|$(VERSION)|g' \
	    libomf.pc.in > $(DESTDIR)$(LIBDIR)/pkgconfig/libomf.pc
	chmod 644 $(DESTDIR)$(LIBDIR)/pkgconfig/libomf.pc

clean:
	rm -f $(BUILD_OBJDIR)/*.o $(BUILD_OBJDIR)/*.d
	rm -f $(BUILD_LIBDIR)/*.a $(BUILD_LIBDIR)/*.so $(BUILD_LIBDIR)/*.so.*
	rm -f $(BIN_TARGETS)
	@if [ -d $(BUILD_OBJDIR) ]; then rmdir --ignore-fail-on-non-empty $(BUILD_OBJDIR) 2>/dev/null || rmdir $(BUILD_OBJDIR) 2>/dev/null || true; fi
	@if [ -d $(BUILD_LIBDIR) ]; then rmdir --ignore-fail-on-non-empty $(BUILD_LIBDIR) 2>/dev/null || rmdir $(BUILD_LIBDIR) 2>/dev/null || true; fi
	@if [ -d $(BUILD_BINDIR) ]; then rmdir --ignore-fail-on-non-empty $(BUILD_BINDIR) 2>/dev/null || rmdir $(BUILD_BINDIR) 2>/dev/null || true; fi

# --- 7. Debian packaging rules ---

orig: $(ORIG_TAR)
$(ORIG_TAR):
	git archive --format=tar --prefix=$(DEB_SOURCE)-$(DEB_UPSTREAM_VER)/ HEAD | xz -T0 > $@
	@echo "Created $@"

deb: orig
	dpkg-buildpackage $(DEB_BUILD_FLAGS)

-include $(DEPS)

.PHONY: all info dirs install clean orig deb
