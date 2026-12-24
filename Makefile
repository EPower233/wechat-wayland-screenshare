CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter
PACKAGES := gio-unix-2.0 libpipewire-0.3 xrandr xext cairo-xlib

.PHONY: all clean install uninstall
all: build/wechat-share-bridge build/libwechat_share_hook.so

build/wechat-share-bridge: src/bridge.c src/portal.c src/portal.h
	@pkg-config --print-errors --exists $(PACKAGES)
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -o $@ src/bridge.c src/portal.c \
	    $$(pkg-config --cflags --libs $(PACKAGES))

build/libwechat_share_hook.so: src/wechat_share_hook.c
	@mkdir -p build
	$(CC) $(CFLAGS) $(CPPFLAGS) $(LDFLAGS) -fPIC -shared -Wl,-z,defs -o $@ $< \
	    $$(pkg-config --cflags --libs glib-2.0) -ldl

clean:
	rm -rf build
install:
	./install.sh
uninstall:
	./uninstall.sh

.PHONY: check
check: all
	bash tests/install.sh
