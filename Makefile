PREFIX      ?= /usr/local
LIBDIR      ?= $(PREFIX)/lib64
BINDIR      ?= $(PREFIX)/bin
CC          ?= gcc
CFLAGS      ?= -O2 -fno-omit-frame-pointer -fPIC -Wall -Wextra -Wno-nonnull-compare
LDFLAGS     ?= -shared -ldl

BUILD_DIR   := build
HOOK_SO     := $(BUILD_DIR)/libwechat_share_hook.so

.PHONY: all clean install uninstall

all: $(HOOK_SO)

$(HOOK_SO): src/wechat_share_hook.c
	@mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) -DBRIDGE_BIN=\"$(BINDIR)/wechat-share-bridge\" -o $@ $< $(LDFLAGS)

clean:
	rm -rf $(BUILD_DIR)

install: all
	./install.sh

uninstall:
	./uninstall.sh
