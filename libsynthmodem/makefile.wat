# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
#
# libsynthmodem - Open Watcom 1.9 / 2.0.  Run it from an empty build directory:
#
#   mkdir b16 & cd b16 & wmake -f ../makefile.wat               16-bit real-mode DOS
#   mkdir b32 & cd b32 & wmake -f ../makefile.wat SYS=dos32     32-bit DOS (DOS/4GW)
#   mkdir bnt & cd bnt & wmake -f ../makefile.wat SYS=nt        Win32 console
#
# The 16-bit build (large model, 8086 + x87 emulation, static objects over 1 KB
# in far segments so DGROUP keeps room for the stack) leaves out V.32/V.32bis,
# V.34 and V.90: each needs 0.7-1.8 MB, more than real mode has.  It carries
# V.21, Bell 103, V.23, V.22, V.22bis and V.29 with V.42/V.42bis/V.44.
# Cross-building from Windows or Linux uses the same commands.  Paths use '/',
# which DOS and Watcom take as well as a backslash.

!ifndef SYS
SYS = dos16
!endif

LOW = smcore.obj fsk.obj v8.obj hshake.obj modem.obj protos.obj ec.obj &
      ec_comp.obj ec_lapm.obj ec_link.obj v22.obj v22dem.obj v22tab.obj &
      v29.obj hayes.obj
HIGH = echo.obj v32.obj v32sup.obj v34.obj v34map.obj v34rx.obj v90.obj v90map.obj

!ifeq SYS dos16
CC = wcc
CFLAGS = -bt=dos -ml -0 -fpi -ox -s -zq -zm -zt=1024 -w4 -i=../include -i=../src
LINKSYS = dos
OBJS = $(LOW)
STACK = 16k
!else
CC = wcc386
CFLAGS = -bt=$(SYS) -3r -fp3 -ox -s -zq -w4 -i=../include -i=../src
!ifeq SYS dos32
LINKSYS = dos4g
!else
LINKSYS = nt
!endif
OBJS = $(LOW) $(HIGH)
STACK = 64k
!endif

.c: ../src

.c.obj: .AUTODEPEND
	$(CC) $(CFLAGS) -fo=$^@ $[@

# Explicit, rather than a search-path list, because wmake separates path lists
# with ';' on DOS and Windows but ':' on Linux hosts.
smcons.obj: ../tools/smcons.c .AUTODEPEND
	$(CC) $(CFLAGS) -fo=$^@ ../tools/smcons.c

smtest.obj: ../test/smtest.c .AUTODEPEND
	$(CC) $(CFLAGS) -fo=$^@ ../test/smtest.c

all: synthmdm.lib smcons.exe smtest.exe .SYMBOLIC

# A response file, since the object list passes DOS's 128-character command line.
synthmdm.lib: $(OBJS)
	%create synthmdm.lbc
	@for %i in ($(OBJS)) do @%append synthmdm.lbc +%i
	wlib -q -n -b $^@ @synthmdm.lbc

smcons.exe: smcons.obj synthmdm.lib
	wlink op q system $(LINKSYS) op stack=$(STACK) name $^@ file smcons.obj library synthmdm.lib

smtest.exe: smtest.obj synthmdm.lib
	wlink op q system $(LINKSYS) op stack=$(STACK) name $^@ file smtest.obj library synthmdm.lib

clean: .SYMBOLIC
	rm -f *.obj *.lib *.exe *.err *.lbc
