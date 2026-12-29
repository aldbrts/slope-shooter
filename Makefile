CC ?= gcc
CFLAGS = -O2 -Wall -Wextra -Wno-unused-parameter
LDLIBS = -lraylib -lenet -lm

slope-shooter: main.c christmas.h updater.h lan.h third_party/dr_flac.h
	$(CC) $(CFLAGS) main.c -o $@ $(LDLIBS)

run: slope-shooter
	./slope-shooter

clean:
	rm -f slope-shooter

# Windows build: cross-compiles with Zig (kept in ~/.local/share/slope-shooter-win, see windows/build.sh) and writes slope-shooter-win64.zip
windows:
	./windows/build.sh

# just download the Windows toolchain and sources
windows-setup:
	./windows/build.sh setup

# Linux test build for a friend (CachyOS/Arch): the game + bundled libs in slope-shooter-linux-x64.tar.gz
linux:
	./linux/package.sh

.PHONY: linux run clean windows windows-setup
