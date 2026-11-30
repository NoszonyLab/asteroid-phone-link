CFLAGS ?= -O2 -g
override CFLAGS += -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Isrc
PKG_CONFIG ?= pkg-config
CLANG ?= clang
SYSTEMD = $(shell $(PKG_CONFIG) --cflags --libs libsystemd)

PROTO = src/mux.c src/session.c
DAEMON = src/main.c src/ev.c src/wake.c src/hci.c src/fast.c src/sdp.c src/tun.c src/packet.c src/flow.c src/link.c \
	src/speed.c src/bus.c src/save.c $(PROTO)
HEADERS = $(wildcard src/*.h)

all: phone-linkd phone-linkctl

phone-linkd: $(DAEMON) $(HEADERS)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(DAEMON) $(SYSTEMD)

phone-linkctl: src/ctl.c
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ src/ctl.c $(SYSTEMD)

# Listens on a unix socket as well; for tests/, never installed
phone-linkd-test: $(DAEMON) $(HEADERS)
	$(CC) $(CFLAGS) -DTEST_TRANSPORT $(LDFLAGS) -o $@ $(DAEMON) $(SYSTEMD)

test-%: tests/test-%.c src/packet.c src/sdp.c src/save.c $(PROTO) $(HEADERS)
	$(CC) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=undefined $(LDFLAGS) -o $@ $< src/packet.c src/sdp.c src/save.c $(PROTO)

fuzz-%: tests/fuzz-%.c src/packet.c src/sdp.c $(PROTO) $(HEADERS)
	$(CLANG) $(CFLAGS) -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=undefined -o $@ $< src/packet.c src/sdp.c $(PROTO)

check: test-mux test-session test-packet test-sdp test-save
	./test-mux && ./test-session && ./test-packet && ./test-sdp && ./test-save

fuzz: fuzz-session fuzz-mux fuzz-packet fuzz-sdp

install: all
	install -D -m 0755 phone-linkd $(DESTDIR)/usr/libexec/phone-linkd
	install -D -m 0755 phone-linkctl $(DESTDIR)/usr/bin/phone-linkctl
	install -D -m 0644 data/phone-link.service $(DESTDIR)/usr/lib/systemd/system/phone-link.service
	install -D -m 0644 data/org.asteroidos.PhoneLink.conf $(DESTDIR)/usr/share/dbus-1/system.d/org.asteroidos.PhoneLink.conf
	install -D -m 0644 data/resolv.conf $(DESTDIR)/etc/resolv-conf.phone-link

clean:
	rm -f phone-linkd phone-linkd-test phone-linkctl test-mux test-session test-packet test-sdp test-save \
		fuzz-session fuzz-mux fuzz-packet fuzz-sdp

.PHONY: all check fuzz install clean
