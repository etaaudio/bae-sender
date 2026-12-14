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
STATE    := /Library/Application Support/BAE

all: ffi driver daemon app

ffi:
	cargo build $(MANIFEST) --release --target $(TARGET)

# The "BAE" output device (a Core Audio HAL plug-in), built like ETA's mac/Driver/build.mk.
driver: build/BAE.driver

build/BAE.driver: driver/BAEDriver.c driver/Info.plist shared/ring.c shared/ring.h shared/bae_shm.h
	rm -rf $@
	mkdir -p $@/Contents/MacOS
	sed 's/__VERSION__/$(VERSION)/' driver/Info.plist > $@/Contents/Info.plist
	$(CC) $(CFLAGS) -fvisibility=hidden -bundle -Ishared driver/BAEDriver.c shared/ring.c -framework CoreFoundation -framework CoreAudio -o $@/Contents/MacOS/BAE
	rm -rf build/BAE.dSYM; [ ! -d $@/Contents/MacOS/BAE.dSYM ] || mv $@/Contents/MacOS/BAE.dSYM build/
	codesign --force -s - $@

# BAE Player: the window (Swift) and the DSP helpers it shows (C, Rust), bundled like
# ETA's mac/App/build.mk. Built without spaces in the path, then bundled.
APP := build/BAE Player.app
app: ffi build/bae-player
	rm -rf "$(APP)" && mkdir -p "$(APP)/Contents/MacOS" "$(APP)/Contents/Resources"
	sed 's/__VERSION__/$(VERSION)/' app/Info.plist > "$(APP)/Contents/Info.plist"
	cp app/BAEPlayer.icns "$(APP)/Contents/Resources/"
	cp build/bae-player "$(APP)/Contents/MacOS/BAE Player"
	codesign --force -s - "$(APP)"

# baed: the effects (app/io.c, Rust DSP) and ETA's eta-send and protocol code (MIT, sender/eta_send.c
# and sender/eta/), with the BAE driver's shared memory as its source (sender/source_bae.c).
DAEMON_SRC := daemon/baed.c app/io.c shared/ring.c sender/eta_send.c sender/sender.c sender/source_bae.c sender/resample.c sender/dsd.c $(wildcard sender/eta/*.c)
DAEMON_OBJ := $(patsubst %.c,build/obj/%.o,$(notdir $(DAEMON_SRC)))
vpath %.c daemon app shared sender sender/eta

daemon: build/baed

build/obj/%.o: %.c sender/*.h sender/eta/*.h app/*.h shared/*.h
	mkdir -p build/obj
	$(CC) $(CFLAGS) -DNET_UDP_ONLY -Ibae-ffi/include -Ishared -Isender -Isender/eta -Iapp -c $< -o $@

build/baed: $(DAEMON_OBJ) $(RLIB)
	$(CC) $(DAEMON_OBJ) $(RLIB) -framework CoreAudio -o $@
	codesign --force -s - $@

# BAE Player is only the window: io.c for the harmonics readout and preset names, no audio.
build/bae-player: app/AudioEngine.swift app/BAEPlayer.swift app/bridging.h build/obj/io.o $(RLIB)
	swiftc -O -swift-version 5 -target arm64-apple-macos$(MACOS) -parse-as-library -Xcc -Ibae-ffi/include -import-objc-header app/bridging.h \
		app/BAEPlayer.swift app/AudioEngine.swift build/obj/io.o $(RLIB) \
		-framework CoreAudio -framework AudioToolbox -framework ServiceManagement -o $@

$(RLIB): bae-ffi/src/lib.rs bae-ffi/src/dsp.rs bae-ffi/Cargo.toml
	cargo build $(MANIFEST) --release --target $(TARGET)

# Development install: needs sudo. Restarting coreaudiod loads the driver (all audio stops for a moment).
# Development install: needs sudo, once (like ETA's installer). The driver goes to the HAL folder,
# baed and its launchd job to their places; restarting coreaudiod loads the driver (audio stops for
# a moment). A pairing BAE Player already made (its DEVICE_ID) moves to baed.
# Build first as yourself (make driver daemon): under sudo this only copies, so build/ stays yours.
install:
	@[ -f build/baed ] && [ -d build/BAE.driver ] || { echo "make driver daemon first (not under sudo)"; exit 1; }
	mkdir -p "$(STATE)" /Library/Logs/BAE
	cp build/baed "$(STATE)/baed"
	[ -f "$(STATE)/device_id" ] || [ ! -f "$$(eval echo ~$$SUDO_USER)/Library/Application Support/BAE Player/device_id" ] || \
		cp "$$(eval echo ~$$SUDO_USER)/Library/Application Support/BAE Player/device_id" "$(STATE)/device_id"
	chown root:wheel "$(STATE)/baed" && chown nobody "$(STATE)" /Library/Logs/BAE
	[ ! -f "$(STATE)/device_id" ] || chown nobody "$(STATE)/device_id"
	cp daemon/com.etaaudio.baed.plist /Library/LaunchDaemons/ && chown root:wheel /Library/LaunchDaemons/com.etaaudio.baed.plist
	launchctl bootout system/com.etaaudio.baed 2>/dev/null || true
	for i in 1 2 3 4 5 6 7 8 9 10; do launchctl print system/com.etaaudio.baed >/dev/null 2>&1 || break; sleep 0.5; done   # bootout returns before the job is gone
	launchctl bootstrap system /Library/LaunchDaemons/com.etaaudio.baed.plist
	rm -rf $(HAL)/BAE.driver
	cp -R build/BAE.driver $(HAL)/
	chown -R root:wheel $(HAL)/BAE.driver
	killall coreaudiod

uninstall:
	launchctl bootout system/com.etaaudio.baed 2>/dev/null || true
	rm -f /Library/LaunchDaemons/com.etaaudio.baed.plist "$(STATE)/baed"
	rm -rf $(HAL)/BAE.driver
	killall coreaudiod

# Rust tests (bae-ffi and dsp.rs's own), the C header, and the driver without coreaudiod.
check: $(RLIB)
	cargo test $(MANIFEST) --release
	clang -std=c11 -Wall -Wextra -Werror -fsyntax-only -x c bae-ffi/include/bae_ffi.h
	mkdir -p build
	$(CC) -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all \
		-DBAE_DRIVER_TEST -Ishared tests/test_driver.c driver/BAEDriver.c shared/ring.c -framework CoreFoundation -framework CoreAudio -o build/test_driver
	build/test_driver
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Iapp \
		tests/test_io.c app/io.c $(RLIB) -framework CoreAudio -o build/test_io
	build/test_io
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ishared \
		tests/test_ring.c shared/ring.c -o build/test_ring
	build/test_ring
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Ishared -Isender -Isender/eta -Iapp \
		tests/test_source.c sender/source_bae.c sender/resample.c sender/dsd.c shared/ring.c app/io.c sender/eta/eta_format.c sender/eta/eta_proto.c $(RLIB) -framework CoreAudio -o build/test_source
	build/test_source
	$(CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Isender \
		tests/test_resample.c sender/resample.c -o build/test_resample
	build/test_resample
	$(CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Isender \
		tests/test_dsd.c sender/dsd.c -o build/test_dsd
	build/test_dsd

lint:
	cargo clippy $(MANIFEST) --all-targets -- -D warnings

clean:
	rm -rf build bae-ffi/target

.PHONY: all ffi driver app install-driver uninstall-driver check lint clean
