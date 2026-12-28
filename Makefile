# OpenCreator WireGuard - native daemon for the Creator 5 (Ingenic X2600E, MIPS32r2 LE)
#
#   make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-
#   make CC=gcc CFLAGS=-O2 STATIC=0     # native test build on a PC
#
# Output: scripts/oc-wireguard (next to scripts/start.sh)

CROSS_COMPILE ?= mips-xburst2-linux-gnu-
CC      := $(CROSS_COMPILE)gcc
STRIP   := $(CROSS_COMPILE)strip
STATIC  ?= 1

CFLAGS  ?= -Os -Wall -Wextra -mips32r2 -mhard-float -mnan=2008 -ffunction-sections -fdata-sections -Wno-format-truncation
LDFLAGS ?= -Wl,--gc-sections
ifeq ($(STATIC),1)
LDFLAGS += -static
endif

TARGET  := scripts/oc-wireguard
SRC     := src/ocwg.c src/wireguard.c src/qrcodegen.c src/sha256.c \
           src/screen.c src/happypage.c src/happyscreen.c src/json.c src/util.c
HDR     := $(wildcard src/*.h)

all: $(TARGET)

$(TARGET): $(SRC) $(HDR)
	$(CC) $(CFLAGS) -pthread $(LDFLAGS) -o $@ $(SRC) -lm -lpthread
	$(STRIP) $@
	chmod 755 $@
	@ls -l $@

clean:
	rm -f $(TARGET)

.PHONY: all clean
