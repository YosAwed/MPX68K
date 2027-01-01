CXX ?= c++
SAN ?= -fsanitize=address,undefined
NATIVE = ../../X68000 Shared/SC55Native

# Checks without ROMs, with sanitizers. Supply ROM_DIR to include the MIDI checks.
.PHONY: all native pan
all: native pan
native:
	@set -eu; dir=$$(mktemp -d); trap 'rm -f "$$dir/test" "$$dir/gs"; rmdir "$$dir"' EXIT; \
	$(CXX) -std=c++14 -O1 $(SAN) -Wall -Wextra test_native.cpp "$(NATIVE)/"*.cpp -o "$$dir/test"; \
	"$$dir/test"; \
	if test -n "$(ROM_DIR)"; then \
	    $(CXX) -std=c++14 -O2 -Wall -Wextra test_native_gs.cpp "$(NATIVE)/"*.cpp -o "$$dir/gs"; \
	    "$$dir/gs" "$(ROM_DIR)"; \
	fi

# Pan of a part, set by CC10 and by GS, on made-up ROMs.
pan:
	@set -eu; dir=$$(mktemp -d); trap 'rm -f "$$dir/pan"; rmdir "$$dir"' EXIT; \
	$(CXX) -std=c++14 -O1 $(SAN) -Wall -Wextra test_pan.cpp "$(NATIVE)/ControlROM.cpp" -o "$$dir/pan"; \
	"$$dir/pan"

# Comparisons with Nuked SC-55, which was removed from this repository. Take the
# adapted copy from the history, outside the source tree, and name its folder:
#   git archive f5a6406 "X68000 Shared/SC55" | tar -x -C /path/to/reference
#   make -C tests/sc55 compare ROM_DIR='/path/to/mk1' \
#       REFERENCE='/path/to/reference/X68000 Shared/SC55/core'
.PHONY: compare
compare:
	@set -eu; test -n "$(ROM_DIR)"; test -n "$(REFERENCE)"; dir=$$(mktemp -d); echo "A/B: $$dir"; \
	$(CXX) -std=c++14 -O2 render_compare.cpp "$(REFERENCE)/"*.cpp -o "$$dir/ref"; \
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
	@set -eu; test -n "$(ROM_DIR)"; test -n "$(REFERENCE)"; dir=$$(mktemp -d); echo "A/B: $$dir"; \
	$(CXX) -std=c++14 -O3 render_compare.cpp "$(REFERENCE)/"*.cpp -o "$$dir/ref"; \
	$(CXX) -std=c++14 -O3 -DNATIVE render_compare.cpp "$(NATIVE)/"*.cpp -o "$$dir/native"; \
	$(CXX) -std=c++14 -O3 catalog_bands.cpp -o "$$dir/bands"; \
	python3 -B compare_catalog.py "$(ROM_DIR)" "$$dir"
