CC = clang
# Where capstone is installed (MacPorts: /opt/local, Homebrew on Apple Silicon: /opt/homebrew).
CAPSTONE ?= /opt/local
UC = third_party/unicorn
CFLAGS = -std=gnu11 -O2 -Wall -Wextra -I$(UC)/include -I$(CAPSTONE)/include -Isrc
# Everything is linked statically except system libraries, so the app bundle
# is self-contained.
LDFLAGS = $(UC)/lib/libunicorn.a $(CAPSTONE)/lib/libcapstone.a -lz -lm -lpthread
CORE = $(filter-out src/main.c,$(wildcard src/*.c))
HDRS = $(wildcard src/*.h)
APP = dist/Ergonomic.app

ergo: src/main.c $(CORE) $(HDRS) $(UC)/lib/libunicorn.a
	$(CC) $(CFLAGS) -o $@ src/main.c $(CORE) $(LDFLAGS)

app: $(APP)/Contents/MacOS/Ergonomic
$(APP)/Contents/MacOS/Ergonomic: src/app_mac.m $(CORE) $(HDRS) $(UC)/lib/libunicorn.a app/Info.plist app/Ergonomic.icns
	mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources
	cp app/Info.plist $(APP)/Contents/Info.plist
	cp app/Ergonomic.icns $(APP)/Contents/Resources/
	$(CC) $(CFLAGS) -fobjc-arc -Wno-unused-parameter -o $@ src/app_mac.m $(CORE) $(LDFLAGS) -framework Cocoa -framework QuartzCore
	codesign --force --sign - $(APP) 2>/dev/null || true

dist: app
	cd dist && rm -f Ergonomic-1.0-macOS.zip && ditto -c -k --keepParent Ergonomic.app Ergonomic-1.0-macOS.zip

# Redraws app/Ergonomic.icns (only needed if you change the icon).
icon: tools/make_icon.m
	$(CC) -fobjc-arc -o tools/make_icon tools/make_icon.m -framework Cocoa
	rm -rf app/Ergonomic.iconset && tools/make_icon app/Ergonomic.iconset
	iconutil -c icns -o app/Ergonomic.icns app/Ergonomic.iconset && rm -rf app/Ergonomic.iconset tools/make_icon

tools/dis: tools/dis.c
	$(CC) -O1 -I$(CAPSTONE)/include -o $@ $< $(CAPSTONE)/lib/libcapstone.a
clean:
	rm -rf ergo tools/dis dist
.PHONY: clean app dist icon
