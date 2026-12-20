# kwm — a minimal dynamic window manager
# See LICENSE file for copyright and license details.

include config.mk

SRC = src/kwm.c src/config.c src/bar.c
OBJ = $(SRC:.c=.o)

all: options kwm

options:
	@echo kwm build options:
	@echo "CFLAGS  = $(CFLAGS)"
	@echo "LDFLAGS = $(LDFLAGS)"
	@echo "CC      = $(CC)"
	@echo "XRANDR  = $(HAS_XRANDR)"
	@echo "ASM     = $(if $(ASM_OBJ),$(ASM_OBJ),disabled)"

kwm: $(OBJ) $(ASM_OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(ASM_OBJ) $(LIBS)

.c.o:
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

.S.o:
	$(CC) $(CPPFLAGS) -c -o $@ $<

clean:
	rm -f kwm $(OBJ) $(ASM_OBJ) test/test-client test/test-asm

install: kwm
	@mkdir -p $(DESTDIR)$(PREFIX)/bin
	cp -f kwm $(DESTDIR)$(PREFIX)/bin/kwm
	chmod 755 $(DESTDIR)$(PREFIX)/bin/kwm
	@mkdir -p $(DESTDIR)$(PREFIX)/share/kwm
	cp -f config $(DESTDIR)$(PREFIX)/share/kwm/config.example 2>/dev/null || true
	@echo "kwm installed. Example config: $(DESTDIR)$(PREFIX)/share/kwm/config.example"
	@echo "Put your own at ~/.config/kwm/config (it is re-read live when you save it)."

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/kwm

# build + run the full test-suite (needs Xvfb; see test/run-tests.sh)
test: all
	bash test/run-tests.sh

.PHONY: all options clean install uninstall test