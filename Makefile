CXX ?= g++
MINGW_CXX ?= x86_64-w64-mingw32-g++
MINGW_DLLTOOL ?= x86_64-w64-mingw32-dlltool

COMMON_FLAGS = -std=c++20 -O2 -Wall -Wextra -Wpedantic -I.
VERSION ?= 1.0.15
PENGVIN_DIR = dist/pengvin/be-passenger
PENGVIN_MODS_DIR ?= $(HOME)/.local/share/PengVIn/mods
PENGVIN_FILES = libbe_passenger.so mod.toml README.md LICENSE icon.svg
VICEHOOK_DIR = dist/vicehook
RELEASE_DIR = dist/release
BUILD_DIR = build

.PHONY: all pengvin install-pengvin vicehook release test clean

all: pengvin vicehook test

pengvin: $(addprefix $(PENGVIN_DIR)/,$(PENGVIN_FILES))

# Install only the mod's packaged files. PengVIn owns .pengvin/ and its settings.
install-pengvin: test
	@test -d "$(PENGVIN_MODS_DIR)" || { echo "PengVIn mods directory not found: $(PENGVIN_MODS_DIR)" >&2; exit 1; }
	@mkdir -p "$(PENGVIN_MODS_DIR)/be-passenger"
	@rsync --checksum --delay-updates --perms --chmod=Fu=rwX,Fgo=rX \
		$(addprefix $(PENGVIN_DIR)/,$(PENGVIN_FILES)) "$(PENGVIN_MODS_DIR)/be-passenger/"
	@for file in $(PENGVIN_FILES); do \
		cmp "$(PENGVIN_DIR)/$$file" "$(PENGVIN_MODS_DIR)/be-passenger/$$file" || exit 1; \
	done
	@echo "Be Passenger $(VERSION) installed in $(PENGVIN_MODS_DIR)/be-passenger"

$(PENGVIN_DIR)/libbe_passenger.so: Makefile core/passenger_core.cpp pengvin/pengvin_main.cpp core/*.hpp pengvin/include/pengvin_mod.h pengvin/exports.map
	@mkdir -p $(PENGVIN_DIR)
	$(CXX) $(COMMON_FLAGS) -fno-math-errno -shared -fPIC -fvisibility=hidden -fvisibility-inlines-hidden \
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

# The catalog accepts at most GLIBC_2.38. Recent Fedora libm versions can
# otherwise introduce sqrtf@GLIBC_2.43 for the (nonnegative) distance calculation.
.PHONY: check-pengvin
check-pengvin: test
	@set -e; lib="$(PENGVIN_DIR)/libbe_passenger.so"; \
		exports=$$(nm -D --defined-only "$$lib" | awk '{print $$3}'); \
		test "$$exports" = pengvin_mod_entry || { echo "Unexpected exports: $$exports" >&2; exit 1; }; \
		deps=$$(LC_ALL=C ldd "$$lib"); \
		if echo "$$deps" | grep -q 'not found'; then echo "$$deps" >&2; exit 1; fi; \
		max=$$(readelf --version-info "$$lib" | grep -oE 'GLIBC_[0-9.]+' | sort -Vu | tail -1); \
		echo "Maximum required glibc symbol: $$max"; \
		test -n "$$max" && test "$$(printf '%s\n' "$$max" GLIBC_2.38 | sort -V | tail -1)" = GLIBC_2.38

release: check-pengvin vicehook
	@mkdir -p $(RELEASE_DIR)
	@rm -f $(RELEASE_DIR)/be-passenger-$(VERSION)-pengvin-linux-x86_64.zip \
	       $(RELEASE_DIR)/be-passenger-$(VERSION)-vicehook-windows.zip
	chmod 0755 $(PENGVIN_DIR) $(PENGVIN_DIR)/libbe_passenger.so
	chmod 0644 $(PENGVIN_DIR)/mod.toml $(PENGVIN_DIR)/icon.svg $(PENGVIN_DIR)/README.md $(PENGVIN_DIR)/LICENSE
	cd dist/pengvin && zip -X ../release/be-passenger-$(VERSION)-pengvin-linux-x86_64.zip be-passenger/ $(addprefix be-passenger/,$(PENGVIN_FILES))
	@cp README.md LICENSE $(VICEHOOK_DIR)/
	chmod 0644 $(VICEHOOK_DIR)/BePassenger.asi $(VICEHOOK_DIR)/BePassenger.ini $(VICEHOOK_DIR)/README.md $(VICEHOOK_DIR)/LICENSE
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
