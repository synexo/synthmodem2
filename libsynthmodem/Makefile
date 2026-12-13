# libsynthmodem - GNU make: Linux, macOS, BSD, and Windows with MinGW / MSYS2.
#
#   make                      library and tools into build/
#   make check                C<->C calls on every protocol, the examples, the console scripts
#   make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar EXE=.exe BUILD=build-win
#                             cross-build for Windows (on Windows itself: make EXE=.exe)
#
#   make LDFLAGS=-static      self-contained Linux binaries
#
# DOS uses Open Watcom instead: wmake -f ../makefile.wat (see that file)
CC      ?= cc
AR      ?= ar
CFLAGS  ?= -O2
BUILD   ?= build
EXE     ?=
LDFLAGS ?=
WARN    = -std=c89 -pedantic -Wall -Wextra -Wno-unused-parameter -Wdeclaration-after-statement -Wno-long-long
CPPFLAGS += -Iinclude -Isrc
LIBS    = -lm
LIBSRC  = $(wildcard src/*.c)
LIBOBJ  = $(LIBSRC:src/%.c=$(BUILD)/%.o)
LIB     = $(BUILD)/libsynthmodem.a
TOOLS   = $(BUILD)/smconsole$(EXE) $(BUILD)/smtest$(EXE) $(BUILD)/smpeer$(EXE) $(BUILD)/ecpeer$(EXE) $(BUILD)/hdata$(EXE) $(BUILD)/hprof$(EXE) $(BUILD)/hcid$(EXE)
EXAMPLES = $(BUILD)/loopback$(EXE) $(BUILD)/hayes2$(EXE)

all: $(LIB) $(TOOLS) $(EXAMPLES)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c src/*.h include/synthmdm.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -c $< -o $@

$(LIB): $(LIBOBJ)
	$(AR) rcs $@ $^

# Windows builds need Winsock for the console's network line.
ifeq ($(EXE),.exe)
NETLIBS = -lws2_32
endif

$(BUILD)/smconsole$(EXE): tools/smcons.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) $(NETLIBS) -o $@

$(BUILD)/smpeer$(EXE): tools/smpeer.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

$(BUILD)/smtest$(EXE): test/smtest.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

$(BUILD)/ecpeer$(EXE): test/ecpeer.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

$(BUILD)/hdata$(EXE): test/hdata.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

$(BUILD)/hcid$(EXE): test/hcid.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

$(BUILD)/hprof$(EXE): test/hprof.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

$(BUILD)/%$(EXE): examples/%.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) $(LDFLAGS) $< $(LIB) $(LIBS) -o $@

check: all
	$(BUILD)/hdata$(EXE)
	$(BUILD)/hprof$(EXE)
	$(BUILD)/hcid$(EXE)
	$(BUILD)/smtest$(EXE) all
	$(BUILD)/loopback$(EXE) V34 && $(BUILD)/hayes2$(EXE) V22B > $(BUILD)/hayes2.log
	BUILD=$(BUILD) EXE=$(EXE) sh test/console/run.sh
	BUILD=$(BUILD) EXE=$(EXE) sh test/console/net.sh

clean:
	rm -rf $(BUILD)

.PHONY: all check clean
