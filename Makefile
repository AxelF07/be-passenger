CXX ?= g++
MINGW_CXX ?= x86_64-w64-mingw32-g++
MINGW_DLLTOOL ?= x86_64-w64-mingw32-dlltool

COMMON_FLAGS = -std=c++20 -O2 -Wall -Wextra -Wpedantic -I.
VERSION ?= 1.0.9
PENGVIN_DIR = dist/pengvin/be-passenger
VICEHOOK_DIR = dist/vicehook
RELEASE_DIR = dist/release
BUILD_DIR = build

.PHONY: all pengvin vicehook release test clean

all: pengvin vicehook test

pengvin: $(PENGVIN_DIR)/libbe_passenger.so $(PENGVIN_DIR)/mod.toml $(PENGVIN_DIR)/icon.svg $(PENGVIN_DIR)/README.md $(PENGVIN_DIR)/LICENSE

$(PENGVIN_DIR)/libbe_passenger.so: core/passenger_core.cpp pengvin/pengvin_main.cpp core/*.hpp pengvin/include/pengvin_mod.h pengvin/exports.map
	@mkdir -p $(PENGVIN_DIR)
	$(CXX) $(COMMON_FLAGS) -shared -fPIC -fvisibility=hidden -fvisibility-inlines-hidden \
		-Wl,--version-script=pengvin/exports.map \
		-Ipengvin/include \
		core/passenger_core.cpp pengvin/pengvin_main.cpp \
		-o $@

$(PENGVIN_DIR)/mod.toml: pengvin/mod.toml
	@mkdir -p $(PENGVIN_DIR)
	cp $< $@

$(PENGVIN_DIR)/icon.svg: pengvin/icon.svg
	@mkdir -p $(PENGVIN_DIR)
	cp $< $@

$(PENGVIN_DIR)/README.md: README.md
	@mkdir -p $(PENGVIN_DIR)
	cp $< $@

$(PENGVIN_DIR)/LICENSE: LICENSE
	@mkdir -p $(PENGVIN_DIR)
	cp $< $@

$(BUILD_DIR)/libViceHook.a: vicehook/ViceHook.def
	@mkdir -p $(BUILD_DIR)
	$(MINGW_DLLTOOL) -d $< -l $@ -D ViceHook.dll

vicehook: $(VICEHOOK_DIR)/BePassenger.asi $(VICEHOOK_DIR)/BePassenger.ini

$(VICEHOOK_DIR)/BePassenger.asi: core/passenger_core.cpp vicehook/vicehook_main.cpp core/*.hpp $(BUILD_DIR)/libViceHook.a
	@mkdir -p $(VICEHOOK_DIR)
	$(MINGW_CXX) $(COMMON_FLAGS) -shared -s \
		-static -static-libgcc -static-libstdc++ \
		core/passenger_core.cpp vicehook/vicehook_main.cpp \
		$(BUILD_DIR)/libViceHook.a \
		-o $@

$(VICEHOOK_DIR)/BePassenger.ini: vicehook/BePassenger.ini
	@mkdir -p $(VICEHOOK_DIR)
	cp $< $@

release: pengvin vicehook
	@mkdir -p $(RELEASE_DIR)
	@rm -f $(RELEASE_DIR)/be-passenger-$(VERSION)-pengvin-linux-x86_64.zip \
	       $(RELEASE_DIR)/be-passenger-$(VERSION)-vicehook-windows.zip
	cd dist/pengvin && zip -r ../release/be-passenger-$(VERSION)-pengvin-linux-x86_64.zip be-passenger
	@cp README.md LICENSE $(VICEHOOK_DIR)/
	cd $(VICEHOOK_DIR) && zip -r ../release/be-passenger-$(VERSION)-vicehook-windows.zip BePassenger.asi BePassenger.ini README.md LICENSE
	@rm -f $(VICEHOOK_DIR)/README.md $(VICEHOOK_DIR)/LICENSE
	sha256sum $(RELEASE_DIR)/be-passenger-$(VERSION)-pengvin-linux-x86_64.zip \
	          $(RELEASE_DIR)/be-passenger-$(VERSION)-vicehook-windows.zip

$(BUILD_DIR)/test_passenger_core: core/passenger_core.cpp tests/test_passenger_core.cpp core/*.hpp pengvin/include/pengvin_mod.h
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(COMMON_FLAGS) -Ipengvin/include \
		core/passenger_core.cpp tests/test_passenger_core.cpp -ldl \
		-o $@

test: pengvin $(BUILD_DIR)/test_passenger_core
	./$(BUILD_DIR)/test_passenger_core $(PENGVIN_DIR)/libbe_passenger.so

clean:
	rm -rf $(BUILD_DIR) dist
