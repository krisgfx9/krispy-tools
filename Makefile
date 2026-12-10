# Builds the Krispy Tools apps with MinGW-w64 (MSYS2 MINGW64/UCRT64 shell, or any mingw g++ on PATH):
#   make                 every app (BatteryHub.exe, NowPlaying.exe, VolumeMixer.exe, Pomodoro.exe, Todo.exe, KrispyTools.exe)
#   make BatteryHub.exe  one app;  make test  the unit tests
CXX      ?= g++
WINDRES  ?= windres
AR       ?= ar
VERSION  ?= 0.0.0
CHANNEL  ?= dev
.DEFAULT_GOAL := all
CXXFLAGS ?= -std=c++17 -Os -Wall -Wno-missing-field-initializers -ffunction-sections -fdata-sections \
            -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
CXXFLAGS += -Ishared
LDFLAGS  ?= -municode -mwindows -static -s -Wl,--gc-sections
LIBS     := -lhid -lsetupapi -lcfgmgr32 -lole32 -loleaut32 -lcomctl32 -lgdi32 -lruntimeobject -lws2_32 -lwinhttp -lbcrypt -lversion -lbluetoothapis -ld3d11 -ldxgi -ld2d1 -ldcomp -ldwmapi -lwinmm
HEADERS  := $(wildcard shared/*.h shared/native/*.h apps/*/src/*.h apps/batteryhub/src/drivers/*.h) build/version.h

# shared/*.cpp goes into one archive: each app links only the shared code it uses.
SHARED_OBJ := $(patsubst %.cpp,build/%.o,$(wildcard shared/*.cpp))
build/libkrispyshared.a: $(SHARED_OBJ)
	$(AR) rcs $@ $^

BATTERYHUB_SRC  := $(wildcard apps/batteryhub/src/*.cpp) $(wildcard apps/batteryhub/src/drivers/*.cpp)
NOWPLAYING_SRC  := $(wildcard apps/nowplaying/src/*.cpp)
VOLUMEMIXER_SRC := $(wildcard apps/volumemixer/src/*.cpp)
POMODORO_SRC    := $(wildcard apps/pomodoro/src/*.cpp)
TODO_SRC        := $(wildcard apps/todo/src/*.cpp)
KRISPYTOOLS_SRC := $(wildcard apps/krispytools/src/*.cpp)
obj = $(patsubst %.cpp,build/%.o,$(1))

all: BatteryHub.exe NowPlaying.exe VolumeMixer.exe Pomodoro.exe Todo.exe KrispyTools.exe

BatteryHub.exe: $(call obj,$(BATTERYHUB_SRC)) build/batteryhub_res.o build/libkrispyshared.a
	$(CXX) $(LDFLAGS) $(filter-out %.a,$^) -o $@ -Lbuild -lkrispyshared $(LIBS)
NowPlaying.exe: $(call obj,$(NOWPLAYING_SRC)) build/nowplaying_res.o build/libkrispyshared.a
	$(CXX) $(LDFLAGS) $(filter-out %.a,$^) -o $@ -Lbuild -lkrispyshared $(LIBS)
VolumeMixer.exe: $(call obj,$(VOLUMEMIXER_SRC)) build/volumemixer_res.o build/libkrispyshared.a
	$(CXX) $(LDFLAGS) $(filter-out %.a,$^) -o $@ -Lbuild -lkrispyshared $(LIBS)
Pomodoro.exe: $(call obj,$(POMODORO_SRC)) build/pomodoro_res.o build/libkrispyshared.a
	$(CXX) $(LDFLAGS) $(filter-out %.a,$^) -o $@ -Lbuild -lkrispyshared $(LIBS)
Todo.exe: $(call obj,$(TODO_SRC)) build/todo_res.o build/libkrispyshared.a
	$(CXX) $(LDFLAGS) $(filter-out %.a,$^) -o $@ -Lbuild -lkrispyshared $(LIBS)
KrispyTools.exe: $(call obj,$(KRISPYTOOLS_SRC)) build/krispytools_res.o build/libkrispyshared.a
	$(CXX) $(LDFLAGS) $(filter-out %.a,$^) -o $@ -Lbuild -lkrispyshared $(LIBS)

build/%.o: %.cpp $(HEADERS)
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -municode -c $< -o $@

build/version.h: scripts/generate-version.ps1 FORCE
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/generate-version.ps1 -Version "$(VERSION)" -Channel "$(CHANNEL)"

# Every lang/*.txt is a built-in UI language: joined into one resource, each after an "@file <name>" line.
build/languages.txt: $(wildcard lang/*.txt)
	@mkdir -p build
	@printf '' > $@; for f in $^; do printf '@file %s\n' "$$(basename $$f .txt)" >> $@; cat "$$f" >> $@; printf '\n' >> $@; done

# The hub keeps only its own phrases of them (KrispyTools.exe stays small).
build/languages-krispytools.txt: $(wildcard lang/*.txt) $(KRISPYTOOLS_SRC) scripts/hub-languages.ps1
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/hub-languages.ps1

# Now Playing carries only the phrases its sources (and the shared code that shows text) use (every app's strings would be half the exe).
build/nowplaying_languages.txt: $(wildcard lang/*.txt) $(wildcard apps/nowplaying/src/*) shared/taskbar.cpp shared/app_volume.cpp shared/game_overlay.cpp scripts/filter-languages.ps1
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/filter-languages.ps1 -Out build/nowplaying_languages.txt -Sources apps/nowplaying/src,shared/taskbar.cpp,shared/app_volume.cpp,shared/game_overlay.cpp
build/nowplaying_res.o: build/nowplaying_languages.txt

# Volume Mixer carries only its own phrases (and the game overlay's; scripts/filter-languages.ps1), not every app's.
build/volumemixer_languages.txt: build/languages.txt scripts/filter-languages.ps1 $(wildcard apps/volumemixer/src/*.cpp apps/volumemixer/src/*.h) shared/game_overlay.cpp
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/filter-languages.ps1 -In build/languages.txt -Out $@ -Sources apps/volumemixer/src,shared/game_overlay.cpp
build/volumemixer_res.o: build/volumemixer_languages.txt

# Pomodoro and To-do show text only from their own sources.
build/pomodoro_languages.txt build/todo_languages.txt: build/%_languages.txt: build/languages.txt scripts/filter-languages.ps1 $(wildcard apps/pomodoro/src/* apps/todo/src/*) shared/taskbar_widget.cpp shared/taskbar.cpp
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/filter-languages.ps1 -In build/languages.txt -Out $@ -Sources apps/$*/src,shared/taskbar_widget.cpp,shared/taskbar.cpp
build/pomodoro_res.o: build/pomodoro_languages.txt
build/todo_res.o: build/todo_languages.txt

# Only the hub's resource needs the hub's language file, so a tree with one app builds without apps/krispytools.
build/krispytools_res.o: build/languages-krispytools.txt
build/%_res.o: apps/%/res/app.rc $(wildcard apps/*/res/*) build/languages.txt build/version.h
	@mkdir -p build
	$(WINDRES) -i $< -o $@ --include-dir apps/$*/res --include-dir build

clean:
	rm -rf build BatteryHub.exe NowPlaying.exe VolumeMixer.exe Pomodoro.exe Todo.exe KrispyTools.exe

test: test-update-core test-update-win test-update-signature test-krispy-manifest
	@mkdir -p build
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/device_aliases_test.cpp -o build/device_aliases_test.exe
	./build/device_aliases_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/alert_rules_test.cpp -o build/alert_rules_test.exe
	./build/alert_rules_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/refresh_policy_test.cpp -o build/refresh_policy_test.exe
	./build/refresh_policy_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/history_model_test.cpp -o build/history_model_test.exe
	./build/history_model_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/runtime_estimate_test.cpp -o build/runtime_estimate_test.exe
	./build/runtime_estimate_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/charge_estimate_test.cpp -o build/charge_estimate_test.exe
	./build/charge_estimate_test.exe
	$(CXX) $(CXXFLAGS) tests/status_json_test.cpp apps/batteryhub/src/status_json.cpp -o build/status_json_test.exe
	./build/status_json_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/armorx_trend_test.cpp -o build/armorx_trend_test.exe
	./build/armorx_trend_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/kysona_hide_test.cpp -o build/kysona_hide_test.exe
	./build/kysona_hide_test.exe
	$(CXX) $(CXXFLAGS) tests/headset_chips_test.cpp apps/batteryhub/src/drivers/headset_chips.cpp -o build/headset_chips_test.exe
	./build/headset_chips_test.exe
	$(CXX) $(CXXFLAGS) tests/launcher_reader_test.cpp apps/batteryhub/src/drivers/darmoshark.cpp -o build/launcher_reader_test.exe
	./build/launcher_reader_test.exe
	$(CXX) $(CXXFLAGS) tests/cbmouse_reader_test.cpp apps/batteryhub/src/drivers/aula.cpp -o build/cbmouse_reader_test.exe
	./build/cbmouse_reader_test.exe
	$(CXX) $(CXXFLAGS) tests/holtek_reader_test.cpp apps/batteryhub/src/drivers/atk_bitmouse.cpp -o build/holtek_reader_test.exe
	./build/holtek_reader_test.exe
	$(CXX) $(CXXFLAGS) tests/autodetect_test.cpp apps/batteryhub/src/drivers/autodetect.cpp -o build/autodetect_test.exe
	./build/autodetect_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/kysona_not_compx_test.cpp -o build/kysona_not_compx_test.exe
	./build/kysona_not_compx_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Iapps/batteryhub/src tests/airpods_protocol_test.cpp -o build/airpods_protocol_test.exe
	./build/airpods_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/reading_freshness_test.cpp -o build/reading_freshness_test.exe
	./build/reading_freshness_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/controller_idle_test.cpp -o build/controller_idle_test.exe
	./build/controller_idle_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/myfinder_layout_test.cpp -o build/myfinder_layout_test.exe
	./build/myfinder_layout_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/strip_place_test.cpp -o build/strip_place_test.exe
	./build/strip_place_test.exe
	$(CXX) $(CXXFLAGS) -static tests/composition_hit_test.cpp -o build/composition_hit_test.exe $(LIBS)
	./build/composition_hit_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/demo_history_test.cpp -o build/demo_history_test.exe
	./build/demo_history_test.exe
	$(CXX) $(CXXFLAGS) tests/aula_mouse_driver_test.cpp apps/batteryhub/src/drivers/aula_mouse.cpp -o build/aula_mouse_driver_test.exe
	./build/aula_mouse_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/darkrim_driver_test.cpp apps/batteryhub/src/drivers/darkrim.cpp -o build/darkrim_driver_test.exe
	./build/darkrim_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/nuphy_driver_test.cpp apps/batteryhub/src/drivers/nuphy.cpp -o build/nuphy_driver_test.exe
	./build/nuphy_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/nuphy_protocol_test.cpp -o build/nuphy_protocol_test.exe
	./build/nuphy_protocol_test.exe
	$(CXX) $(CXXFLAGS) tests/maono_driver_test.cpp apps/batteryhub/src/drivers/maono.cpp -o build/maono_driver_test.exe
	./build/maono_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/playstation_driver_test.cpp apps/batteryhub/src/drivers/playstation.cpp -o build/playstation_driver_test.exe
	./build/playstation_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/hub_5565_headsets_test.cpp apps/batteryhub/src/drivers/hub_5565_headsets.cpp -o build/hub_5565_headsets_test.exe
	./build/hub_5565_headsets_test.exe
	$(CXX) $(CXXFLAGS) tests/astro_driver_test.cpp apps/batteryhub/src/drivers/astro.cpp -o build/astro_driver_test.exe
	./build/astro_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/corsair_bragi_driver_test.cpp apps/batteryhub/src/drivers/corsair.cpp -o build/corsair_bragi_driver_test.exe
	./build/corsair_bragi_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/steelseries_mouse_test.cpp apps/batteryhub/src/drivers/steelseries.cpp -o build/steelseries_mouse_test.exe
	./build/steelseries_mouse_test.exe
	$(CXX) $(CXXFLAGS) tests/pulsar_feinmann_test.cpp apps/batteryhub/src/drivers/pulsar.cpp -o build/pulsar_feinmann_test.exe
	./build/pulsar_feinmann_test.exe
	$(CXX) $(CXXFLAGS) tests/razer_barracuda_chroma_test.cpp apps/batteryhub/src/drivers/razer_headset.cpp -o build/razer_barracuda_chroma_test.exe
	./build/razer_barracuda_chroma_test.exe
	$(CXX) $(CXXFLAGS) tests/razer_barracuda_x_test.cpp apps/batteryhub/src/drivers/razer_headset.cpp -o build/razer_barracuda_x_test.exe
	./build/razer_barracuda_x_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/bt_session_gate_test.cpp -o build/bt_session_gate_test.exe
	./build/bt_session_gate_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/rapoo_protocol_test.cpp -o build/rapoo_protocol_test.exe
	./build/rapoo_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/sony_inzone_protocol_test.cpp -o build/sony_inzone_protocol_test.exe
	./build/sony_inzone_protocol_test.exe
	$(CXX) $(CXXFLAGS) tests/rapoo_driver_test.cpp apps/batteryhub/src/drivers/rapoo.cpp -o build/rapoo_driver_test.exe
	./build/rapoo_driver_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/rawm_protocol_test.cpp -o build/rawm_protocol_test.exe
	./build/rawm_protocol_test.exe
	$(CXX) $(CXXFLAGS) tests/rawm_driver_test.cpp apps/batteryhub/src/drivers/rawm.cpp -o build/rawm_driver_test.exe
	./build/rawm_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/ninjutso_driver_test.cpp apps/batteryhub/src/drivers/ninjutso.cpp -o build/ninjutso_driver_test.exe
	./build/ninjutso_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/dareu_driver_test.cpp apps/batteryhub/src/drivers/dareu.cpp -o build/dareu_driver_test.exe
	./build/dareu_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/raigor_driver_test.cpp apps/batteryhub/src/drivers/raigor.cpp -o build/raigor_driver_test.exe
	./build/raigor_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/cherry_driver_test.cpp apps/batteryhub/src/drivers/cherry.cpp -o build/cherry_driver_test.exe
	./build/cherry_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/cherry_xtrfy_driver_test.cpp apps/batteryhub/src/drivers/cherry.cpp -o build/cherry_xtrfy_driver_test.exe
	./build/cherry_xtrfy_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/ninjutso_cable_test.cpp apps/batteryhub/src/drivers/ninjutso.cpp -o build/ninjutso_cable_test.exe
	./build/ninjutso_cable_test.exe
	$(CXX) $(CXXFLAGS) tests/machenike_driver_test.cpp apps/batteryhub/src/drivers/machenike.cpp -o build/machenike_driver_test.exe
	./build/machenike_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/niceboy_driver_test.cpp apps/batteryhub/src/drivers/niceboy.cpp -o build/niceboy_driver_test.exe
	./build/niceboy_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/redragon_evision_driver_test.cpp apps/batteryhub/src/drivers/redragon_evision.cpp -o build/redragon_evision_driver_test.exe
	./build/redragon_evision_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/alienware_driver_test.cpp apps/batteryhub/src/drivers/alienware.cpp -o build/alienware_driver_test.exe
	./build/alienware_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/audeze_driver_test.cpp apps/batteryhub/src/drivers/audeze.cpp -o build/audeze_driver_test.exe
	./build/audeze_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/roccat_driver_test.cpp apps/batteryhub/src/drivers/roccat.cpp -o build/roccat_driver_test.exe
	./build/roccat_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/mchose_modern_driver_test.cpp apps/batteryhub/src/drivers/mchose_modern.cpp -o build/mchose_modern_driver_test.exe
	./build/mchose_modern_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/mchose_v9pro_driver_test.cpp apps/batteryhub/src/drivers/mchose_v9pro.cpp -o build/mchose_v9pro_driver_test.exe
	./build/mchose_v9pro_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/mchose_driver_test.cpp apps/batteryhub/src/drivers/mchose.cpp -o build/mchose_driver_test.exe
	./build/mchose_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/mchose_keyboard_driver_test.cpp apps/batteryhub/src/drivers/mchose_keyboard.cpp -o build/mchose_keyboard_driver_test.exe
	./build/mchose_keyboard_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/ajazz_aj139_driver_test.cpp apps/batteryhub/src/drivers/misc_mice.cpp apps/batteryhub/src/drivers/xenta_protocol.cpp -o build/ajazz_aj139_driver_test.exe
	./build/ajazz_aj139_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/vgn_driver_test.cpp apps/batteryhub/src/drivers/vgn.cpp -o build/vgn_driver_test.exe
	./build/vgn_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/beiying_driver_test.cpp apps/batteryhub/src/drivers/eweadn.cpp -o build/beiying_driver_test.exe
	./build/beiying_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/vaxee_driver_test.cpp apps/batteryhub/src/drivers/vaxee.cpp -o build/vaxee_driver_test.exe
	./build/vaxee_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/nzxt_driver_test.cpp apps/batteryhub/src/drivers/nzxt.cpp -o build/nzxt_driver_test.exe
	./build/nzxt_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/akg_driver_test.cpp apps/batteryhub/src/drivers/akg.cpp -o build/akg_driver_test.exe
	./build/akg_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/eightbitdo_driver_test.cpp apps/batteryhub/src/drivers/eightbitdo.cpp -o build/eightbitdo_driver_test.exe
	./build/eightbitdo_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/finalmouse_driver_test.cpp apps/batteryhub/src/drivers/finalmouse.cpp -o build/finalmouse_driver_test.exe
	./build/finalmouse_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/keychron_driver_test.cpp apps/batteryhub/src/drivers/keychron.cpp -o build/keychron_driver_test.exe
	./build/keychron_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/hyperx_haste_driver_test.cpp apps/batteryhub/src/drivers/hyperx.cpp -o build/hyperx_haste_driver_test.exe
	./build/hyperx_haste_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/hyperx_dart_driver_test.cpp apps/batteryhub/src/drivers/hyperx.cpp -o build/hyperx_dart_driver_test.exe
	./build/hyperx_dart_driver_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Iapps/batteryhub/src tests/jbl_speaker_protocol_test.cpp -o build/jbl_speaker_protocol_test.exe
	./build/jbl_speaker_protocol_test.exe
	$(CXX) $(CXXFLAGS) tests/jbl_quantum810_driver_test.cpp apps/batteryhub/src/drivers/jbl.cpp -o build/jbl_quantum810_driver_test.exe
	./build/jbl_quantum810_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/hyperx_cloud_flight_s_driver_test.cpp apps/batteryhub/src/drivers/hyperx.cpp -o build/hyperx_cloud_flight_s_driver_test.exe
	./build/hyperx_cloud_flight_s_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/aula_sc580_test.cpp apps/batteryhub/src/drivers/aula.cpp -o build/aula_sc580_test.exe
	./build/aula_sc580_test.exe
	$(CXX) $(CXXFLAGS) tests/hyperx_stinger_driver_test.cpp apps/batteryhub/src/drivers/hyperx.cpp -o build/hyperx_stinger_driver_test.exe
	./build/hyperx_stinger_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/hyperx_stinger2_driver_test.cpp apps/batteryhub/src/drivers/hyperx.cpp -o build/hyperx_stinger2_driver_test.exe
	./build/hyperx_stinger2_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/rongyuan_driver_test.cpp apps/batteryhub/src/drivers/rongyuan.cpp -o build/rongyuan_driver_test.exe
	./build/rongyuan_driver_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/galaxy_buds_protocol_test.cpp -o build/galaxy_buds_protocol_test.exe
	./build/galaxy_buds_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/sony_headphones_protocol_test.cpp -o build/sony_headphones_protocol_test.exe
	./build/sony_headphones_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/soundcore_protocol_test.cpp -o build/soundcore_protocol_test.exe
	./build/soundcore_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/logitech_g435_0adf_test.cpp -o build/logitech_g435_0adf_test.exe
	./build/logitech_g435_0adf_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/logitech_g435_0acb_driver_test.cpp -o build/logitech_g435_0acb_driver_test.exe
	./build/logitech_g435_0acb_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/logitech_g735_driver_test.cpp apps/batteryhub/src/drivers/logitech_g735.cpp -o build/logitech_g735_driver_test.exe
	./build/logitech_g735_driver_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Iapps/batteryhub/src tests/xenta_protocol_test.cpp apps/batteryhub/src/drivers/xenta_protocol.cpp -o build/xenta_protocol_test.exe
	./build/xenta_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/coarse_level_test.cpp -o build/coarse_level_test.exe
	./build/coarse_level_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/battery_sanity_test.cpp -o build/battery_sanity_test.exe
	./build/battery_sanity_test.exe
	$(CXX) $(CXXFLAGS) tests/playstation_ds4_usb_test.cpp apps/batteryhub/src/drivers/playstation.cpp -o build/playstation_ds4_usb_test.exe
	./build/playstation_ds4_usb_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/incott_protocol_test.cpp -o build/incott_protocol_test.exe
	./build/incott_protocol_test.exe
	$(CXX) $(CXXFLAGS) -Iapps/batteryhub/src tests/incott_driver_test.cpp apps/batteryhub/src/drivers/misc_mice.cpp apps/batteryhub/src/drivers/xenta_protocol.cpp -o build/incott_driver_test.exe
	./build/incott_driver_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/labels_test.cpp apps/batteryhub/src/labels.cpp -o build/labels_test.exe
	./build/labels_test.exe
	$(CXX) $(CXXFLAGS) tests/brands_test.cpp apps/batteryhub/src/brands.cpp -o build/brands_test.exe
	./build/brands_test.exe
	$(CXX) $(CXXFLAGS) tests/hid_events_test.cpp apps/batteryhub/src/drivers/event_decoders.cpp apps/batteryhub/src/drivers/logitech_events.cpp -o build/hid_events_test.exe
	./build/hid_events_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/g435_estimate_test.cpp -o build/g435_estimate_test.exe
	./build/g435_estimate_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/battery_intelligence_test.cpp apps/batteryhub/src/battery_intelligence.cpp shared/i18n.cpp -o build/battery_intelligence_test.exe
	./build/battery_intelligence_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/dashboard_model_test.cpp apps/batteryhub/src/battery_intelligence.cpp shared/i18n.cpp -o build/dashboard_model_test.exe
	./build/dashboard_model_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/multi_battery_test.cpp -o build/multi_battery_test.exe
	./build/multi_battery_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/xbox_bluetooth_identity_test.cpp -o build/xbox_bluetooth_identity_test.exe
	./build/xbox_bluetooth_identity_test.exe
	$(CXX) $(CXXFLAGS) tests/jabra_driver_test.cpp apps/batteryhub/src/drivers/jabra.cpp -o build/jabra_driver_test.exe
	./build/jabra_driver_test.exe
	$(CXX) $(CXXFLAGS) tests/pulsar_driver_test.cpp apps/batteryhub/src/drivers/pulsar.cpp -o build/pulsar_driver_test.exe
	./build/pulsar_driver_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/gamesir_ble_protocol_test.cpp -o build/gamesir_ble_protocol_test.exe
	./build/gamesir_ble_protocol_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/fastpair_stream_test.cpp -o build/fastpair_stream_test.exe
	./build/fastpair_stream_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/hotkey_model_test.cpp -o build/hotkey_model_test.exe
	./build/hotkey_model_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/headset_settings_test.cpp -o build/headset_settings_test.exe
	./build/headset_settings_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/app_volume_test.cpp -o build/app_volume_test.exe
	./build/app_volume_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/nowplaying_logic_test.cpp -o build/nowplaying_logic_test.exe
	./build/nowplaying_logic_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/volumemixer_settings_test.cpp -o build/volumemixer_settings_test.exe
	./build/volumemixer_settings_test.exe
	$(CXX) -std=c++17 -O2 -Wall -Wextra tests/pomodoro_model_test.cpp -o build/pomodoro_model_test.exe
	./build/pomodoro_model_test.exe
	$(CXX) -std=c++17 -O2 -Wall -Wextra tests/todo_model_test.cpp -o build/todo_model_test.exe
	./build/todo_model_test.exe
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/game_overlay_test.cpp -o build/game_overlay_test.exe
	./build/game_overlay_test.exe

test-update-core:
	@mkdir -p build
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/update_core_test.cpp shared/update_core.cpp -o build/update_core_test.exe
	./build/update_core_test.exe

test-update-signature: build/version.h
	@mkdir -p build
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/update_signature_test.cpp shared/update_signature.cpp -o build/update_signature_test.exe -lbcrypt
	./build/update_signature_test.exe

test-update-win: build/version.h build/batteryhub_res.o
	@mkdir -p build
	$(CXX) -Ishared -std=c++17 -O2 -Wall tests/update_win_test.cpp shared/update_core.cpp shared/update_signature.cpp shared/update_download.cpp shared/i18n.cpp build/batteryhub_res.o \
	    -o build/update_win_test.exe -lwinhttp -lbcrypt -lcomctl32 -lversion -lole32
	./build/update_win_test.exe

test-krispy-manifest:
	@mkdir -p build
	$(CXX) -Ishared -std=c++17 -O2 -Wall -Wextra tests/krispy_manifest_test.cpp apps/krispytools/src/manifest.cpp shared/update_core.cpp 	    -o build/krispy_manifest_test.exe
	./build/krispy_manifest_test.exe

FORCE:

.PHONY: all clean test test-update-core test-update-win test-update-signature test-krispy-manifest FORCE
