CXX ?= c++
CORE = ../../X68000 Shared/SC55/core
SAN ?= -fsanitize=address,undefined
.PHONY: all clean
all:
	$(CXX) -std=c++14 -O1 -g $(SAN) test_bridge.cpp \
		"$(CORE)/mcu.cpp" "$(CORE)/mcu_interrupt.cpp" \
		"$(CORE)/mcu_opcodes.cpp" "$(CORE)/mcu_timer.cpp" \
		"$(CORE)/pcm.cpp" "$(CORE)/submcu.cpp" -o /tmp/mpx68k-test-sc55
	/tmp/mpx68k-test-sc55
clean:
	rm -f /tmp/mpx68k-test-sc55

# Optional: make -C tests/sc55 rom ROM_DIR='/path/to/your/SC-55 ROM folder'
.PHONY: rom
rom:
	$(CXX) -std=c++14 -O2 test_rom.cpp \
		"$(CORE)/mcu.cpp" "$(CORE)/mcu_interrupt.cpp" \
		"$(CORE)/mcu_opcodes.cpp" "$(CORE)/mcu_timer.cpp" \
		"$(CORE)/pcm.cpp" "$(CORE)/submcu.cpp" -o /tmp/mpx68k-test-sc55-rom
	/tmp/mpx68k-test-sc55-rom "$(ROM_DIR)"

# Optional native mk1 checks. Supply ROM_DIR to include the v1.21 MIDI checks.
NATIVE = ../../X68000 Shared/SC55Native
.PHONY: native
native:
	@set -eu; dir=$$(mktemp -d); trap 'rm -f "$$dir/test" "$$dir/gs"; rmdir "$$dir"' EXIT; \
	$(CXX) -std=c++14 -O2 -Wall -Wextra test_native.cpp "$(NATIVE)/"*.cpp -o "$$dir/test"; \
	"$$dir/test"; \
	if test -n "$(ROM_DIR)"; then \
	    $(CXX) -std=c++14 -O2 -Wall -Wextra test_native_gs.cpp "$(NATIVE)/"*.cpp -o "$$dir/gs"; \
	    "$$dir/gs" "$(ROM_DIR)"; \
	fi

# make -C tests/sc55 compare ROM_DIR='/path/to/mk1'
.PHONY: compare
compare:
	@set -eu; test -n "$(ROM_DIR)"; dir=$$(mktemp -d); echo "A/B: $$dir"; \
	$(CXX) -std=c++14 -O2 render_compare.cpp "$(CORE)/"*.cpp -o "$$dir/ref"; \
	$(CXX) -std=c++14 -O2 -DNATIVE render_compare.cpp "$(NATIVE)/"*.cpp -o "$$dir/native"; \
	for key in 48 60 72; do \
	    "$$dir/ref" "$(ROM_DIR)" "$$dir/ref$$key.raw" "$$key" > "$$dir/ref$$key.log"; \
	    "$$dir/native" "$(ROM_DIR)" "$$dir/native$$key.raw" "$$key"; \
	done; \
	for mode in dry hall chorus; do \
	    "$$dir/ref" "$(ROM_DIR)" "$$dir/ref-$$mode.raw" "$$mode" > "$$dir/ref-$$mode.log"; \
	    "$$dir/native" "$(ROM_DIR)" "$$dir/native-$$mode.raw" "$$mode"; \
	done; \
	python3 compare_audio.py "$$dir"; \
	python3 -B compare_response.py "$$dir"

# Full dry sweep, including bank aliases and per-key drum assignments.
.PHONY: compare-catalog
compare-catalog:
	@set -eu; test -n "$(ROM_DIR)"; dir=$$(mktemp -d); echo "A/B: $$dir"; \
	$(CXX) -std=c++14 -O3 render_compare.cpp "$(CORE)/"*.cpp -o "$$dir/ref"; \
	$(CXX) -std=c++14 -O3 -DNATIVE render_compare.cpp "$(NATIVE)/"*.cpp -o "$$dir/native"; \
	$(CXX) -std=c++14 -O3 catalog_bands.cpp -o "$$dir/bands"; \
	python3 -B compare_catalog.py "$(ROM_DIR)" "$$dir"
