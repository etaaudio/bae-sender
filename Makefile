# eta-bae build (GNU make 3.81, as shipped with macOS). Design: docs/designs/eta-bae.md, items 3 and 9.
# ponytail: bench and pkg arrive with Phase 5.
VERSION  := 0.1.0
MACOS    := 14.2
TARGET   := aarch64-apple-darwin
MANIFEST := --manifest-path bae-ffi/Cargo.toml
RLIB     := bae-ffi/target/$(TARGET)/release/libbae_ffi.a
CC       := clang -arch arm64 -mmacosx-version-min=$(MACOS)
CFLAGS   := -O2 -g -std=c11 -Wall -Wextra -Werror
HAL      := /Library/Audio/Plug-Ins/HAL

all: ffi driver app

ffi:
	cargo build $(MANIFEST) --release --target $(TARGET)

# The "BAE" output device (a Core Audio HAL plug-in), built like ETA's mac/Driver/build.mk.
driver: build/BAE.driver

build/BAE.driver: driver/BAEDriver.c driver/Info.plist
	rm -rf $@
	mkdir -p $@/Contents/MacOS
	sed 's/__VERSION__/$(VERSION)/' driver/Info.plist > $@/Contents/Info.plist
	$(CC) $(CFLAGS) -fvisibility=hidden -bundle driver/BAEDriver.c -framework CoreFoundation -framework CoreAudio -o $@/Contents/MacOS/BAE
	rm -rf build/BAE.dSYM; [ ! -d $@/Contents/MacOS/BAE.dSYM ] || mv $@/Contents/MacOS/BAE.dSYM build/
	codesign --force -s - $@

# BAE Player: the audio callback (C), the engine and window (Swift), the DSP (Rust), bundled like
# ETA's mac/App/build.mk. Built without spaces in the path, then bundled.
APP := build/BAE Player.app
app: ffi build/bae-player
	rm -rf "$(APP)" && mkdir -p "$(APP)/Contents/MacOS" "$(APP)/Contents/Resources"
	sed 's/__VERSION__/$(VERSION)/' app/Info.plist > "$(APP)/Contents/Info.plist"
	cp app/BAEPlayer.icns "$(APP)/Contents/Resources/"
	cp build/bae-player "$(APP)/Contents/MacOS/BAE Player"
	codesign --force -s - "$(APP)"

# The sender: ETA's eta-send and protocol code (MIT, sender/eta_send.c and sender/eta/), with the
# BAE device as its source (sender/source_bae.c) and the ring from the audio callback (app/ring.c).
SENDER_SRC := sender/eta_send.c sender/sender.c sender/source_bae.c app/ring.c $(wildcard sender/eta/*.c)
SENDER_OBJ := $(patsubst %.c,build/obj/%.o,$(notdir $(SENDER_SRC)))
vpath %.c sender sender/eta app

build/obj/%.o: %.c sender/*.h sender/eta/*.h app/*.h
	mkdir -p build/obj
	$(CC) $(CFLAGS) -DNET_UDP_ONLY -Ibae-ffi/include -Isender -Isender/eta -Iapp -c $< -o $@

build/bae-player: build/obj/io.o $(SENDER_OBJ) app/AudioEngine.swift app/BAEPlayer.swift app/bridging.h $(RLIB)
	swiftc -O -swift-version 5 -target arm64-apple-macos$(MACOS) -parse-as-library -Xcc -Ibae-ffi/include -import-objc-header app/bridging.h \
		app/BAEPlayer.swift app/AudioEngine.swift build/obj/io.o $(SENDER_OBJ) $(RLIB) \
		-framework CoreAudio -framework AudioToolbox -framework ServiceManagement -o $@

$(RLIB): bae-ffi/src/lib.rs bae-ffi/src/dsp.rs bae-ffi/Cargo.toml
	cargo build $(MANIFEST) --release --target $(TARGET)

# Development install: needs sudo. Restarting coreaudiod loads the driver (all audio stops for a moment).
install-driver: driver
	rm -rf $(HAL)/BAE.driver
	cp -R build/BAE.driver $(HAL)/
	chown -R root:wheel $(HAL)/BAE.driver
	killall coreaudiod

uninstall-driver:
	rm -rf $(HAL)/BAE.driver
	killall coreaudiod

# Rust tests (bae-ffi and dsp.rs's own), the C header, and the driver without coreaudiod.
check: $(RLIB)
	cargo test $(MANIFEST) --release
	clang -std=c11 -Wall -Wextra -Werror -fsyntax-only -x c bae-ffi/include/bae_ffi.h
	mkdir -p build
	$(CC) -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
		tests/test_driver.c driver/BAEDriver.c -framework CoreFoundation -framework CoreAudio -o build/test_driver
	build/test_driver
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Iapp \
		tests/test_io.c app/io.c app/ring.c $(RLIB) -framework CoreAudio -o build/test_io
	build/test_io
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Iapp \
		tests/test_ring.c app/ring.c -o build/test_ring
	build/test_ring

lint:
	cargo clippy $(MANIFEST) --all-targets -- -D warnings

clean:
	rm -rf build bae-ffi/target

.PHONY: all ffi driver app install-driver uninstall-driver check lint clean
