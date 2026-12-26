# eta-bae build (GNU make 3.81, as shipped with macOS). Design: docs/designs/eta-bae.md, items 3 and 9.
# ponytail: pkg arrives with Phase 5.
VERSION := $(shell cat VERSION)
MACOS    := 14.2
TARGET   := aarch64-apple-darwin
MANIFEST := --manifest-path bae-ffi/Cargo.toml
RLIB     := bae-ffi/target/$(TARGET)/release/libbae_ffi.a
CC       := clang -arch arm64 -mmacosx-version-min=$(MACOS)
CFLAGS   := -O2 -g -std=c11 -Wall -Wextra -Werror
# What ships is linked with -S: no debug map, which would hold the paths (and user name) of the Mac that built it.
HAL      := /Library/Audio/Plug-Ins/HAL
STATE    := /Library/Application Support/BAE

all: ffi driver daemon app

ffi:
	cargo build $(MANIFEST) --release --target $(TARGET)

# The "BAE" output device (a Core Audio HAL plug-in), built like ETA's mac/Driver/build.mk.
driver: build/BAE.driver

build/BAE.driver: driver/BAEDriver.c driver/Info.plist shared/ring.c shared/ring.h shared/bae_shm.h Makefile VERSION
	rm -rf $@
	mkdir -p $@/Contents/MacOS
	sed 's/__VERSION__/$(VERSION)/' driver/Info.plist > $@/Contents/Info.plist
	$(CC) $(CFLAGS) -fvisibility=hidden -Wl,-S -bundle -Ishared driver/BAEDriver.c shared/ring.c -framework CoreFoundation -framework CoreAudio -o $@/Contents/MacOS/BAE
	rm -rf build/BAE.dSYM; [ ! -d $@/Contents/MacOS/BAE.dSYM ] || mv $@/Contents/MacOS/BAE.dSYM build/
	codesign --force -s - $@

# BAE Player: the window (Swift) and the DSP helpers it shows (C, Rust), bundled like
# ETA's mac/App/build.mk. Built without spaces in the path, then bundled.
APP := build/BAE Player.app
# It carries BAE's system parts in Contents/Resources/Install and installs them itself (installer/install.sh,
# on first launch, with an administrator's password): the DMG is drag-to-Applications.
# Its icon is app/BAEPlayer.icon, in glass layers (Icon Composer opens it). After a change, with Xcode 26 or newer:
#   xcrun actool "$PWD/app/BAEPlayer.icon" --compile "$PWD/app" --app-icon BAEPlayer --platform macosx --minimum-deployment-target 14.0 --output-partial-info-plist /dev/null
app: ffi build/bae-player driver daemon
	rm -rf "$(APP)" && mkdir -p "$(APP)/Contents/MacOS" "$(APP)/Contents/Resources/Install"
	sed 's/__VERSION__/$(VERSION)/' app/Info.plist > "$(APP)/Contents/Info.plist"
	cp app/BAEPlayer.icns app/Assets.car "$(APP)/Contents/Resources/"
	cp build/bae-player "$(APP)/Contents/MacOS/BAE Player"
	cp -R build/BAE.driver "$(APP)/Contents/Resources/Install/"
	cp build/baed daemon/com.etaaudio.baed.plist installer/install.sh installer/uninstall.sh "$(APP)/Contents/Resources/Install/"
	date +%s > "$(APP)/Contents/Resources/Install/build"   # which parts are newer: BAE Player never installs older ones
	codesign --force -s - "$(APP)"

# baed: the effects (app/io.c, Rust DSP) and ETA's sender (MIT), built unchanged from the eta-sender submodule; sender/eta_send.c
# wraps its main.c, with the BAE driver's shared memory as its source (sender/source_bae.c).
ETA_INC := -Ieta-sender/mac/Shared -Ieta-sender/eta-protocol/third_party/monocypher -Ieta-sender/eta-protocol/third_party/sha-2 -Ieta-sender/eta-protocol/common -Ieta-sender/linux/eta-send -Ieta-sender/windows   # after -Isender: BAE has its own status.h and player.h
UPD_SRC := eta-sender/eta-protocol/common/eta_update.c $(addprefix eta-sender/eta-protocol/third_party/,monocypher/monocypher.c monocypher/monocypher-ed25519.c sha-2/sha-256.c)   # updating the receiver
ETA_SRC := $(addprefix eta-sender/eta-protocol/common/,eta_clock.c eta_conf.c eta_format.c eta_proto.c eta_testsignal.c eta_timeline.c) eta-sender/linux/eta-send/net_tx_udp.c $(UPD_SRC)
ifeq ($(wildcard eta-sender/eta-protocol/common/eta_proto.c),)
$(error ETA is missing: git submodule update --init --recursive)
endif
DAEMON_SRC := daemon/baed.c app/io.c shared/ring.c sender/eta_send.c sender/sender.c sender/update.c sender/source_bae.c sender/resample.c sender/dsd.c $(ETA_SRC)
DAEMON_OBJ := $(patsubst %.c,build/obj/%.o,$(notdir $(DAEMON_SRC)))
vpath %.c daemon app shared sender eta-sender/eta-protocol/common eta-sender/linux/eta-send eta-sender/eta-protocol/third_party/monocypher eta-sender/eta-protocol/third_party/sha-2

daemon: build/baed

build/obj/eta_send.o: eta-sender/linux/eta-send/main.c
build/obj/update.o: eta-sender/mac/Daemon/update.c eta-sender/mac/Daemon/etad.h
build/obj/baed.o: Makefile VERSION
build/obj/baed.o: CFLAGS += -DBAE_VERSION='"$(VERSION)"'
build/obj/%.o: %.c sender/*.h eta-sender/eta-protocol/common/*.h eta-sender/linux/eta-send/net_tx.h eta-sender/windows/source_drv.h app/*.h shared/*.h
	mkdir -p build/obj
	$(CC) $(CFLAGS) -DNET_UDP_ONLY -Ibae-ffi/include -Ishared -Isender $(ETA_INC) -Iapp -c $< -o $@

build/baed: $(DAEMON_OBJ) $(RLIB)
	$(CC) -Wl,-S $(DAEMON_OBJ) $(RLIB) -framework CoreAudio -framework SystemConfiguration -framework CoreFoundation -o $@
	codesign --force -s - $@

# BAE Player is only the window: io.c for the harmonics readout and preset names, no audio.
build/bae-player: eta-sender/mac/App/EtaPanel.swift app/Advice.swift app/AudioEngine.swift app/BAEPlayer.swift app/Floating.swift app/Install.swift app/CheckUpdate.swift app/UpdateReceiver.swift app/bridging.h build/obj/io.o $(RLIB)
	swiftc -O -Xlinker -S -swift-version 5 -target arm64-apple-macos$(MACOS) -parse-as-library -Xcc -Ibae-ffi/include -import-objc-header app/bridging.h \
		app/BAEPlayer.swift app/Floating.swift app/Advice.swift app/AudioEngine.swift app/Install.swift app/CheckUpdate.swift app/UpdateReceiver.swift eta-sender/mac/App/EtaPanel.swift build/obj/io.o $(RLIB) \
		-framework CoreAudio -framework AudioToolbox -framework ServiceManagement -o $@

$(RLIB): bae-ffi/src/lib.rs bae-ffi/src/dsp.rs bae-ffi/Cargo.toml
	cargo build $(MANIFEST) --release --target $(TARGET)

# Development install, as BAE Player's Install button does it (installer/install.sh from the built app):
# needs sudo; Core Audio restarts (sound stops for a moment). Build first as yourself (make app):
# under sudo this only copies, so build/ stays yours.
install:
	@[ -d "$(APP)/Contents/Resources/Install" ] || { echo "make app first (not under sudo)"; exit 1; }
	sh "$(APP)/Contents/Resources/Install/install.sh" "$(APP)/Contents/Resources/Install"

# As BAE Player's "Uninstall BAE…": the driver, baed, settings, and this built app (rebuild with make app).
uninstall:
	sh installer/uninstall.sh "$(APP)"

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
	$(CC) -O2 -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Iapp \
		tests/test_switch.c app/io.c $(RLIB) -framework CoreAudio -o build/test_switch
	build/test_switch
	$(CC) -O2 -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Iapp \
		tests/test_conv.c app/io.c $(RLIB) -framework CoreAudio -o build/test_conv
	build/test_conv
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ishared \
		tests/test_ring.c shared/ring.c -o build/test_ring
	build/test_ring
	$(CC) -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Ishared -Isender $(ETA_INC) -Iapp \
		tests/test_source.c sender/source_bae.c sender/resample.c sender/dsd.c shared/ring.c app/io.c eta-sender/eta-protocol/common/eta_format.c eta-sender/eta-protocol/common/eta_proto.c $(RLIB) -framework CoreAudio -o build/test_source
	build/test_source
	$(CC) -O2 -std=c11 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Ibae-ffi/include -Ishared -Isender $(ETA_INC) -Iapp \
		tests/test_amp.c sender/source_bae.c sender/resample.c sender/dsd.c shared/ring.c app/io.c eta-sender/eta-protocol/common/eta_format.c eta-sender/eta-protocol/common/eta_proto.c $(RLIB) -framework CoreAudio -o build/test_amp
	build/test_amp
	$(CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Isender \
		tests/test_resample.c sender/resample.c -o build/test_resample
	build/test_resample
	$(CC) $(CFLAGS) -Isender tests/test_resample.c sender/resample.c -o build/test_resample_shipped
	build/test_resample_shipped shipped
	$(CC) -O2 -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -Isender \
		tests/test_dsd.c sender/dsd.c -o build/test_dsd
	build/test_dsd
	$(CC) -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -DNET_UDP_ONLY -Ibae-ffi/include -Ishared -Isender $(ETA_INC) -Iapp \
		tests/test_state.c $(filter-out build/obj/baed.o,$(DAEMON_OBJ)) $(RLIB) -framework CoreAudio -framework SystemConfiguration -framework CoreFoundation -o build/test_state
	build/test_state
	$(CC) -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -DNET_UDP_ONLY -Ibae-ffi/include -Ishared -Isender $(ETA_INC) -Iapp \
		tests/test_sender.c $(filter-out build/obj/baed.o,$(DAEMON_OBJ)) $(RLIB) -framework CoreAudio -framework SystemConfiguration -framework CoreFoundation -o build/test_sender
	build/test_sender
	$(CC) -std=c11 -g -Wall -Wextra -fsanitize=address,undefined -fno-sanitize-recover=all -DNET_UDP_ONLY -Ibae-ffi/include -Ishared -Isender $(ETA_INC) -Iapp \
		tests/test_update.c $(filter-out build/obj/baed.o build/obj/net_tx_udp.o,$(DAEMON_OBJ)) $(RLIB) -framework CoreAudio -framework SystemConfiguration -framework CoreFoundation -o build/test_update
	printf '%s\n' 0 1 2 3 4 5 6 | xargs -P 7 -n 1 build/test_update
	swiftc -swift-version 5 -parse-as-library -target arm64-apple-macos$(MACOS) app/CheckUpdate.swift app/UpdateReceiver.swift tests/check_update_test.swift -o build/check_update_test
	build/check_update_test
	swiftc -swift-version 5 -parse-as-library -target arm64-apple-macos$(MACOS) app/Advice.swift eta-sender/mac/App/EtaPanel.swift eta-sender/tests/panel_stub.swift tests/advice_test.swift -o build/advice_test
	build/advice_test

# What the filters and the DSD modulator cost, in percent of a core.
bench:
	mkdir -p build
	$(CC) $(CFLAGS) -Isender tests/bench.c sender/resample.c sender/dsd.c -o build/bench
	build/bench

lint:
	cargo clippy $(MANIFEST) --all-targets -- -D warnings

clean:
	rm -rf build bae-ffi/target

.PHONY: all bench ffi driver app install-driver uninstall-driver check lint clean
