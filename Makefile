.DELETE_ON_ERROR:

SAMPLE_RATE = 8000

TARGETS += generic

AVR_FLASH_MAX_SIZE ?= 4096

AVR_CC = avr-gcc
HAVE_AVR_GCC := $(findstring $(shell command -v $(AVR_CC) >/dev/null && $(AVR_CC) -dumpmachine),avr)
ifneq ($(HAVE_AVR_GCC),)
TARGETS += build/hw/avr-top
TARGETS += check-flash-size
TARGETS += build/sim/sim-lemta.elf build/sim/sim-lemta.addr
else
$(warning No AVR compiler `$(AVR_CC)` was found; skipping AVR compilation)
endif

HAVE_SIMAVR := $(shell pkg-config --exists simavr && echo 1)
ifneq ($(HAVE_SIMAVR),)
TARGETS += build/sim/sim-avr-top
TARGETS += build/sim/sim-avr.elf
else
$(warning No simavr installed; skipping the ELF simulator)
endif

SIMAVR_CPPFLAGS := $(shell pkg-config --cflags-only-I simavr libelf)
SIMAVR_LDFLAGS := $(shell pkg-config --libs-only-L simavr libelf)
SIMAVR_LIBS := $(shell pkg-config --libs simavr libelf)

# The pack's own model of this part, which a second driver runs the same
# firmware through. The model arrives as the shared library its pack ships
# inside the pinned lemta checkout: an x86-64 Linux .so, built by that
# checkout's own docker/Dockerfile. Nothing here builds or copies it, and no
# ordinary target needs it. The gates that run the library name it through
# LEMTA_PREFIX and say skip when it is missing, which is why only the ELF
# that runs under it is gated on the AVR compiler above, while the checks
# that run the library wait for the checkout, the library and a container
# host, all of which scripts/test-sim-lemta.sh re-checks itself.
export LEMTA_PREFIX ?=

# The driver for that model needs no library at link time, because the
# interface arrives through dlopen at run time, so this builds anywhere a
# C11 compiler lives; it runs only where the pack's x86-64 Linux library
# lives, which the gates under `test-slow` arrange.
TARGETS += build/sim/sim-lemta-top

ifneq ($(DEBUG),)
CFLAGS += -g -O0
CXXFLAGS += -g -O0
LDFLAGS += -g -O0
CPPFLAGS += -DDEBUG
else
CPPFLAGS += -DNDEBUG
endif

CFLAGS += -Wall -Wextra -Wunused
CFLAGS += -Wc++-compat -Wno-error=c++-compat
CFLAGS += $(if $(WERROR),-Werror,-Wno-error)

CPPFLAGS += -std=c11

# Look for generated files in the base directory
build/host/coeff.o build/host/sine-precomp%.o build/hw/coeff.o build/hw/sine-precomp%.o: CPPFLAGS += -I.

ifneq ($(LTO),0)
LTO_FLAGS += -flto
endif

CPPFLAGS += $(if $(ENCODE_BITS),-DENCODE_BITS=$(ENCODE_BITS))
CPPFLAGS += $(if $(DECODE_BITS),-DDECODE_BITS=$(DECODE_BITS))

CPPFLAGS += -DSAMPLE_RATE=$(SAMPLE_RATE)

SOURCES = $(notdir $(wildcard src/*.c))

all: $(TARGETS)

.PHONY: test
test: all

test: test-gen-decode
.PHONY: test-gen-decode
test-gen-decode: build/host/gen build/host/listen
	./scripts/test-gen-decode.sh

test: test-start-bit
.PHONY: test-start-bit
test-start-bit: build/host/gen build/host/listen
	./scripts/test-start-bit.sh

test: test-coeffs
.PHONY: test-coeffs
test-coeffs: build/host/gen build/host/listen
	./scripts/test-coeffs.sh

test: test-framing
.PHONY: test-framing
test-framing: build/host/gen build/host/listen
	./scripts/test-framing.sh

# The `generic` target builds things that need no special hardware.
generic: build/host/gen build/host/listen build/host/sine-gen-8bit build/host/sine-gen-16bit
generic: build/host/sim-top

test: test-sim
.PHONY: test-sim
test-sim: build/host/gen build/host/listen
	./scripts/test-sim.sh

test: test-sim-avr
.PHONY: test-sim-avr
test-sim-avr: build/host/gen build/host/listen build/sim/sim-avr-top build/sim/sim-avr.elf build/sim/sim-avr.eeprom
	./scripts/test-sim-avr.sh

# This branch's default path is `test-slow`, not `test`: `make test` is the
# fast host suite. Even the trimmed model tier runs to tens of minutes on the
# host that measured it, at about a third of a second per waveform sample
# under the model, so the tiers that run the pack's library land here, where
# the whole-waveform gate already was, and `test` stays runnable with no
# lemta checkout, no container host and no x86-64 hardware at all. The
# measurements behind those numbers are recorded in lemta-findings.md, as is
# the host where the model's ADC handler never fires: there the gate's driver
# bounds the events that hand the decoder no measurement, so the tier comes
# back bad with a line naming the count instead of running until it is killed.
# That bound counts events, and a host that emulates the model's library pays
# minutes per event, so its verdict is hours in; the tier belongs on a host
# that runs the library at native speed.
.PHONY: test-slow
test-slow: test

# The model gate on the trimmed waveform: scripts/sim-gate.sh's gate_waveform
# cut keeps the characters and drops the carrier runs, proving on the host
# demodulator that the trimmed audio decodes to the same text, so the tier
# answers about the framing rather than about the carrier coverage.
test-slow: test-sim-lemta-fast
.PHONY: test-sim-lemta-fast
test-sim-lemta-fast: build/host/gen build/host/listen build/sim/sim-lemta-top build/sim/sim-lemta.elf build/sim/sim-lemta.addr
	GATE_TRIM_BITS=20 ./scripts/test-sim-lemta.sh

# The same gate on the whole waveform, which is the coverage the other two
# simulator gates have: gen frames its output with about eight thousand
# samples of constant carrier before the first bit edge, and a model run costs
# about a third of a second per sample of it. Reachable by name, deliberately
# out of `make test` and out of `test-slow`.
.PHONY: test-sim-lemta
test-sim-lemta: build/host/gen build/host/listen build/sim/sim-lemta-top build/sim/sim-lemta.elf build/sim/sim-lemta.addr
	./scripts/test-sim-lemta.sh

# The same gate on an x86-64 Linux instance, which is where the model's library
# runs at native speed instead of under emulation, and where the whole-waveform
# tier stops costing an hour. scripts/aws-sim-lemta.sh uploads this tree's
# git-tracked files plus the firmware ELF and the address file only a link can
# produce, compiles the gate's host side there, runs the gate, and copies the
# log back under .tynsel-aws. It says skip when no instance is named, when the
# named instance has no address to ssh to, or when the image is neither there
# nor pullable, so a host with no AWS account configured has nothing to fail,
# and neither target is in any test path at all.
test-sim-lemta-aws:
	./scripts/aws-sim-lemta.sh

test-sim-lemta-aws-fast:
	GATE_TRIM_BITS=20 ./scripts/aws-sim-lemta.sh

.PHONY: test-sim-lemta-aws test-sim-lemta-aws-fast

# The slow tier with the model gate on an x86-64 instance instead of the local
# container: the fast host suite runs first as usual, then the trimmed gate
# runs where the library executes natively -- about a quarter of a second a
# waveform sample all-in on the m6i.large the measured runs used, against 1.59
# under emulation -- so the tier that costs hours locally costs about half an
# hour there. An instance the caller already has is reused through
# LEMTA_INSTANCE, and nothing in the tree ever terminates it.
# CREATE_LEMTA_INSTANCE=1 launches one through scripts/aws-sim-lemta-up.sh
# and evals its export line; an instance this target launched is terminated
# after the gate unless LEMTA_TEARDOWN=0 keeps it, so a failed or abandoned
# run stops billing by itself, and the up script terminates one itself when
# its own bring-up fails after the launch. LEMTA_LAUNCH_MODE=spot asks for
# Spot instances that terminate on interruption, with a type fallback list
# (LEMTA_INSTANCE_TYPES); scripts/aws-sim-lemta-down.sh terminates a tagged
# instance on demand. With neither knob set the tier says skip rather than
# fail, the way the model's other optional gates do.
.PHONY: test-slow-aws
test-slow-aws: test
	@if [ -n "$$LEMTA_INSTANCE" ]; then \
		echo "reusing instance $$LEMTA_INSTANCE"; \
		GATE_TRIM_BITS=20 ./scripts/aws-sim-lemta.sh; \
	elif [ "$$CREATE_LEMTA_INSTANCE" = "1" ]; then \
		lemta_up=$$(./scripts/aws-sim-lemta-up.sh); \
		up_rc=$$?; \
		if [ $$up_rc -ne 0 ]; then exit $$up_rc; fi; \
		eval "$$lemta_up"; \
		echo "launched instance $$LEMTA_INSTANCE for the gate"; \
		GATE_TRIM_BITS=20 ./scripts/aws-sim-lemta.sh; \
		gate_rc=$$?; \
		if [ "$$LEMTA_TEARDOWN" != "0" ]; then \
			./scripts/aws-sim-lemta-down.sh; \
		fi; \
		exit $$gate_rc; \
	else \
		echo "skip: test-slow-aws needs LEMTA_INSTANCE naming a running instance, or CREATE_LEMTA_INSTANCE=1 to launch one" >&2; \
	fi

# The simulator compiles src/avr-top.c against the stand-in headers in src/sim,
# so the embedded sources are compiled and run on a host that has no AVR toolchain.
# -Dmain= lets src/sim/top.c own main() and call the firmware's.
build/host/sim-top.o: ENCODE_BITS = 8
build/host/sim-top.o: DECODE_BITS = 16
build/host/sim-top.o: CPPFLAGS += -Isrc/sim -Dmain=firmware_main
build/host/sim-top.o: src/avr-top.c | build/host
	$(COMPILE.c) -o $@ $<

build/host/sim-driver.o: CPPFLAGS += -Isrc/sim -Isrc
build/host/sim-driver.o: src/sim/top.c | build/host
	$(COMPILE.c) -o $@ $<

build/host/sim-top: build/host/coeff.o
build/host/sim-top: build/host/decode-16bit.o
build/host/sim-top: build/host/decode-static-16bit.o
build/host/sim-top: build/host/encode-8bit.o
build/host/sim-top: build/host/sim-driver.o
build/host/sim-top: build/host/sim-top.o
build/host/sim-top: build/host/sine-8bit.o
build/host/sim-top: LDLIBS += -lm

# The ELF the ELF simulator runs: the same objects the embedded build links,
# with src/sim/host.c as the host end of the link instead of src/hw/host.c's
# bench stub. The RS-232 driver that will play that role on the bench is not
# written yet, so until it is, only the simulator's ELF links a real one, and
# `avr-top` is left linkless on purpose. The object is compiled by the AVR
# toolchain like every other object in the ELF, and reaches the link's field
# offsets through src/sim-avr/registers.h, the same header src/sim-avr/sim-avr-top.c
# uses to fill and drain the link from underneath the stopped firmware.
build/hw/sim-host.o: CPPFLAGS += -Isrc -Isrc/sim-avr
build/hw/sim-host.o: src/sim/host.c | build/hw
	$(COMPILE.c) -o $@ $<

build/sim/sim-avr.elf: ENCODE_BITS = 8
build/sim/sim-avr.elf: DECODE_BITS = 16
build/sim/sim-avr.elf: build/hw/avr-top.o
build/sim/sim-avr.elf: build/hw/sine-precomp-8bit.o
build/sim/sim-avr.elf: build/hw/encode-8bit.o
build/sim/sim-avr.elf: build/hw/decode-16bit.o
build/sim/sim-avr.elf: build/hw/decode-static-16bit.o
build/sim/sim-avr.elf: build/hw/coeff.o
build/sim/sim-avr.elf: build/hw/sim-host.o
build/sim/sim-avr.elf: | build/sim
	$(AVR_CC) $(AVR_OPTFLAGS) $(AVR_ARCH_FLAGS) -o $@ $(filter %.o,$^) $(LDLIBS)

# The ELF's EEPROM content in the flat form the ELF simulator wants. This part's
# linker puts the `.eeprom` section at the fiction 0x810000, which no loadable
# segment covers, so the ELF reader gives the simulator no chunk for it the way
# it does for the flash and the RAM: the simulator has to be handed the bytes
# beside the ELF, and it places them at the cell the firmware's own EEPROM
# accessor reads (see src/sim-avr/sim-avr-top.c's -E option).
build/sim/sim-avr.eeprom: build/sim/sim-avr.elf
	avr-objcopy -j .eeprom -O binary $< $@

build/sim/sim-avr-top.o: CPPFLAGS += -Isrc/sim-avr $(SIMAVR_CPPFLAGS)
build/sim/sim-avr-top.o: src/sim-avr/sim-avr-top.c | build/sim
	$(COMPILE.c) -o $@ $<

build/sim/sim-avr-top: build/sim/sim-avr-top.o
build/sim/sim-avr-top: LDFLAGS += $(SIMAVR_LDFLAGS)
build/sim/sim-avr-top: LDLIBS += $(SIMAVR_LIBS) -lm

# The ELF the pack's own model of this part runs: the same firmware sources,
# compiled against the toolchain's real device headers instead of the modem
# block src/sim-avr/avr/io.h stands in for. -DTYNSEL_SIM_LEMTA is what makes
# that header stand aside, and src/avr-top.c's branches under it configure the
# part's clock master and result flag the way the model's silicon answers them.
# The codec matches the libsimavr gate's widths exactly: 8 bit out through the
# DAC, 16 bit in through the ADC's result register. Same widths, different
# directions: this model answers the ADC with a conversion of its own, so the
# gate scripts/test-sim-lemta.sh runs checks the boot, the rhythm and the RAM
# host link, not the waveform the other gate carries.
build/hw/avr-top-lemta.o: ENCODE_BITS = 8
build/hw/avr-top-lemta.o: DECODE_BITS = 16
# The EEPROM is the one header this flavor does not take from the toolchain,
# and the reason is measured rather than assumed: with <avr/eeprom.h> real, this
# part links a 16-byte .eeprom load segment at the fiction 0x810000, which the
# loader maps into the data segment as 0x10000, while the part's own description
# gives the RAM as Origin 0x803f00 for 0x100 bytes, so the model answers that
# write with no and the loader calls it fatal before the firmware has run a
# byte. src/sim-lemta/avr/eeprom.h keeps the configuration where the CPU can
# read it, the way src/sim/avr/eeprom.h does for the plain simulator, and the
# registers, the interrupt flag and the sleep modes still come from the real
# headers, which is what this gate consults the model about.
build/hw/avr-top-lemta.o: CPPFLAGS += -Isrc/sim-lemta
build/hw/avr-top-lemta.o: CPPFLAGS += -DTYNSEL_SIM_LEMTA=1
build/hw/avr-top-lemta.o: src/avr-top.c | build/hw
	$(COMPILE.c) -o $@ $<

# The host end is the lemta one: src/sim-lemta/host.c, sized from src/sim-lemta
# /registers.h to the 256 bytes of RAM this model gives the part rather than
# the 576 the libsimavr map gives it. host.c's own directory comes first on
# the quote include, so this object gets the lemta struct and its buffers.
build/hw/lemta-host.o: CPPFLAGS += -Isrc -DTYNSEL_SIM_LEMTA=1
build/hw/lemta-host.o: src/sim-lemta/host.c | build/hw
	$(COMPILE.c) -o $@ $<

build/sim/sim-lemta.elf: ENCODE_BITS = 8
build/sim/sim-lemta.elf: DECODE_BITS = 16
build/sim/sim-lemta.elf: build/hw/avr-top-lemta.o
build/sim/sim-lemta.elf: build/hw/sine-precomp-8bit.o
build/sim/sim-lemta.elf: build/hw/encode-8bit.o
build/sim/sim-lemta.elf: build/hw/decode-16bit.o
build/sim/sim-lemta.elf: build/hw/decode-static-16bit.o
build/sim/sim-lemta.elf: build/hw/coeff.o
build/sim/sim-lemta.elf: build/hw/lemta-host.o
build/sim/sim-lemta.elf: | build/sim
	$(AVR_CC) $(AVR_OPTFLAGS) $(AVR_ARCH_FLAGS) -o $@ $(filter %.o,$^) $(LDLIBS)

# The addresses only a link can tell: where tynsel_sim_host and the firmware's
# interrupt_flags landed in this ELF. The driver reads them to reach the buffers
# the firmware's own host_read and host_write use, and to raise that flag cell
# at whatever distance the link placed it, published the way the pack's own demo
# publishes the addresses its simulator harness needs.
AVR_NM ?= avr-nm
build/sim/sim-lemta.addr: build/sim/sim-lemta.elf
	$(AVR_NM) $< | awk '$$3 == "tynsel_sim_host" || $$3 == "interrupt_flags" { print $$3, "0x" $$1 }' > $@

# The driver for the second simulator. It needs no library at link time,
# because the interface arrives through dlopen at run time, so this builds
# anywhere a C11 compiler lives; it runs only where the pack's x86-64 Linux
# library lives, which scripts/test-sim-lemta.sh arranges. dlopen needs no
# flag where dlfcn.h lives in libc, and one where it does not.
build/sim/sim-lemta-top.o: CPPFLAGS += -Isrc/sim-lemta -Isrc/sim-avr
build/sim/sim-lemta-top.o: src/sim-lemta/sim-lemta-top.c | build/sim
	$(COMPILE.c) -o $@ $<

build/sim/sim-lemta-top: build/sim/sim-lemta-top.o
build/sim/sim-lemta-top: LDLIBS += $(if $(filter Linux,$(shell uname -s)),-ldl)

build/host/sine-gen%: AVR_CPPFLAGS =#ensure we do not get flags meant for embedded
build/host/sine-gen%: AVR_CFLAGS =#  ensure we do not get flags meant for embedded
build/host/sine-gen%: AVR_LDFLAGS =# ensure we do not get flags meant for embedded
build/host/sine-gen%: CC = cc#       ensure we do not get compiler meant for embedded
build/host/sine-gen-%: LDLIBS += -lm
build/host/sine-gen-%: build/host/sine-gen-%.o build/host/sine-%.o | build/host
	$(LINK.c) -o $@ $^ $(LDLIBS)

build/hw/encode-% build/host/encode-%: ENCODE_BITS = $(BITWIDTH)
build/hw/decode-% build/host/decode-%: DECODE_BITS = $(BITWIDTH)

build/hw/sine-% build/host/sine-%: ENCODE_BITS = $(BITWIDTH)

%-8bit.d  %-8bit.o:  BITWIDTH = 8
%-16bit.d %-16bit.o: BITWIDTH = 16

build/host/%-8bit.o:  %.c | build/host ; $(COMPILE.c) -o $@ $<
build/host/%-16bit.o: %.c | build/host ; $(COMPILE.c) -o $@ $<
build/hw/%-8bit.o:    %.c | build/hw   ; $(COMPILE.c) -o $@ $<
build/hw/%-16bit.o:   %.c | build/hw   ; $(COMPILE.c) -o $@ $<

build/hw/coeff% build/host/coeff%: CPPFLAGS += -DNOTCH_WIDTH=150

.SECONDARY: build/host/sine-gen-8bit.o build/host/sine-gen-16bit.o
SINETABLE_GAIN = 1.0
sinetable_%_16b.h: build/host/sine-gen-16bit
	$(realpath $^) $$(echo $* | (IFS=_; read a b ; echo $$a)) $(SINETABLE_GAIN) > $@
sinetable_%_8b.h: build/host/sine-gen-8bit
	$(realpath $^) $$(echo $* | (IFS=_; read a b ; echo $$a)) $(SINETABLE_GAIN) > $@

# The precomputed sine table is generated, and sine-precomp.c reaches it
# only through macros, which make cannot read as a dependency: the objects
# that include the table say which table their compile asks for, the 64u
# coming from WAVE_TABLE_SIZE in src/sine.h. Without these lines a tree
# that has never built the table fails the compile rather than generating
# it, which only stayed invisible because no target built for the plain
# AVR toolchain had ever needed the table.
build/host/sine-precomp-8bit.o: sinetable_64u_8b.h
build/host/sine-precomp-16bit.o: sinetable_64u_16b.h
build/hw/sine-precomp-8bit.o: sinetable_64u_8b.h
build/hw/sine-precomp-16bit.o: sinetable_64u_16b.h

-include avr-site.mk

build/hw/%: CC = $(AVR_CC)
build/hw/%: LD = $(AVR_CC)

AVR_OPTFLAGS ?= -Os $(LTO_FLAGS)

# The microcontroller the embedded build is for. avr-site.mk or the command line
# can override it. Without -mmcu, avr/io.h defines no DAC0, ADC0, or GPIOR0, so
# src/avr-top.c would not compile at all; the part named here has to offer both
# a DAC, which modulates the audio, and an ADC, which clocks the samples.
F_MCU ?= attiny412
AVR_ARCH_FLAGS ?= -mmcu=$(F_MCU)

AVR_CPPFLAGS += $(ARCH_FLAGS) $(AVR_ARCH_FLAGS)
build/hw/%: CPPFLAGS += $(AVR_CPPFLAGS)

AVR_CFLAGS += $(AVR_OPTFLAGS)
AVR_CFLAGS += -fshort-enums
AVR_CFLAGS += -Wpadded
build/hw/%.o: CFLAGS += $(AVR_CFLAGS)

AVR_LDFLAGS += $(AVR_OPTFLAGS)
AVR_LDFLAGS += $(ARCH_FLAGS) $(AVR_ARCH_FLAGS)
build/hw/%: LDFLAGS += $(AVR_LDFLAGS)

# Look for AVR-specific headers for relevant targets:
build/hw/%: private CPPFLAGS += -Isrc/platform/avr
# The ELF the simulator loads is the firmware under the pack's own peripheral
# map: src/sim-avr/registers.h says where its ADC, DAC and clock cells live,
# and the driver that feeds and drains the link is built from the same header.
# This comes ahead of the toolchain's -isystem directory, so <avr/io.h> resolves
# to src/sim-avr/avr/io.h, the stand-in device layer, rather than to the real
# one; the real layer's ADC0.DATA sits at 0x0610 where the map says 0x0600, so
# a firmware built against it reads the sample from a cell the driver never
# writes, and demodulates nothing.
build/hw/%.o: CPPFLAGS += -Isrc/sim-avr
# Fall back to non-specific headers:
CPPFLAGS += -idirafter src/platform/default

define top-recipe
.SECONDEXPANSION:
build/$1/avr-top build/$1/avr-top.o: ENCODE_BITS = 8
build/$1/avr-top build/$1/avr-top.o: DECODE_BITS = 16
build/$1/avr-top: build/$1/sine-precomp-$$$$(ENCODE_BITS)bit.o
build/$1/avr-top: build/$1/encode-$$$$(ENCODE_BITS)bit.o
build/$1/avr-top: build/$1/decode-$$$$(DECODE_BITS)bit.o
build/$1/avr-top: build/$1/decode-static-$$$$(DECODE_BITS)bit.o
build/$1/avr-top: build/$1/coeff.o
endef
$(foreach f,hw sim,$(eval $(call top-recipe,$f)))

build/sim/avr-top: build/sim/host.o
build/hw/avr-top: build/hw/host.o

build/hw/avr-top: build/hw/host.o

FLASH_SECTIONS = text data vectors
%.hex: %
	avr-objcopy $(FLASH_SECTIONS:%=-j .%) -O ihex $< $@

# The same sections of the same ELF in the flat form the flash loader wants.
# `avr-objcopy -O binary` lays the included sections down from the lowest address
# to the highest, and this part's ELF keeps its code at 0 with the initialized
# data's load image right behind it, so the image is 2324 bytes rather than the
# 32 K a RAM run address would have padded it out to.
%.bin: %
	avr-objcopy $(FLASH_SECTIONS:%=-j .%) -O binary $< $@

# The trigger the image's size is measured against, and the reason the image is
# part of `all': `check-flash-size` depends on it, so the ordinary build both
# writes the flat image and measures it. The check is its own phony target rather
# than a second command in the image's recipe because a recipe only runs when
# its target is out of date, which would let a build that merely tightened the
# budget pass an image it had already accepted.
#
# Nothing in this toolchain's link bounds the flash region for the part `F_MCU`
# names: an ELF whose `.text` is 20000 bytes links without complaint, so an
# image that has outgrown the chip is silent unless something measures it. The
# default is the 4096 bytes of flash the image is budgeted against here, against
# which the current firmware measures 2324 bytes.
.PHONY: check-flash-size
check-flash-size: build/hw/avr-top.bin
	@image_bytes=$$(wc -c < $<); \
	if [ "$$image_bytes" -gt "$(AVR_FLASH_MAX_SIZE)" ]; then \
		printf 'avr-top.bin: %s bytes of flash image, over the %s byte trigger\n' \
			"$$image_bytes" "$(AVR_FLASH_MAX_SIZE)" >&2; \
		exit 1; \
	fi

ifneq ($(DEBUG),)
gen listen: CFLAGS += -O3
endif

vpath %.c src

build/host/gen: build/host/encode-16bit.o
build/host/gen: build/host/encode-8bit.o
build/host/gen: build/host/sine-16bit.o
build/host/gen: build/host/sine-8bit.o
build/host/gen: LDLIBS += -lm
build/host/listen: build/host/decode-16bit.o
build/host/listen: build/host/decode-8bit.o
build/host/listen: build/host/decode-heap-16bit.o
build/host/listen: build/host/decode-heap-8bit.o
build/host/listen: build/host/coeff.o

# The frequencies come from FREQUENCY_LIST in src/types.h. avr-cpp would do the
# same job, but a host without the AVR toolchain installed would then regenerate
# this header with no frequencies at all, and the redirection would leave an
# empty file behind that the compiler only reports on later.
FREQUENCIES = $(shell echo 'FREQUENCY_LIST(FLATTEN3)' | $(CC) -E -P -x c - $(CPPFLAGS) -imacros src/types.h -D'FLATTEN3(X,Y,Z)=Z')
# A fresh checkout writes coeffs_8000_150_.h before scripts/gen_notch.m, so
# the generator always timestamps newer than the checked-in header. With the
# generator as a plain prerequisite, the second `make` in a clean clone (CI
# runs `make all` and then `make test`) regenerates the header, which needs
# Octave, and hosts without it fail the build with `octave-cli: No such file
# or directory`. The header is checked in precisely so that an ordinary build
# needs no Octave, so make the prerequisite conditional; refresh the header
# deliberately with `make REGEN_COEFFS=1 coeffs_8000_150_.h` after editing
# gen_notch.m or the FREQUENCY_LIST in src/types.h. The recipe names the
# generator by path rather than through `$<`, because after `make clobber`
# the header is missing and must be regenerated with REGEN_COEFFS unset.
coeffs_%.h: $(if $(REGEN_COEFFS),scripts/gen_notch.m)
	$(realpath scripts/gen_notch.m) $$(echo $* | (IFS=_; read sample_rate notch_width rest ; echo $$sample_rate $$notch_width)) $(FREQUENCIES) > $@

# coeff.c reaches the header only through a macro, which can be invisible to
# `-MMD`.
build/host/coeff.o build/hw/coeff.o: coeffs_8000_150_.h

# Generate dependency files as objects are compiled, and read them back on the
# next run. The block that used to iterate over $(PATS) never ran: PATS was
# never defined, and neither were OBJ_PREFIXES, OBJ_SUFFIXES, or SOURCES, which
# it consumed.
%.o: CFLAGS += -MMD
-include *.d

# Disable built-in rules for predictability with separated build directories.
.SUFFIXES:

build/host: ; mkdir -p $@
build/host/%.o build/host/%.d: %.c | build/host
	$(COMPILE.c) -o $@ $<

build/hw: ; mkdir -p $@
build/hw/%.o build/hw/%.d: %.c | build/hw
	$(COMPILE.c) -o $@ $<
build/hw/%.o build/hw/%.d: src/hw/%.c | build/hw
	$(COMPILE.c) -o $@ $<

build/sim: ; mkdir -p $@
build/sim/%.o build/sim/%.d: %.c | build/sim
	$(COMPILE.c) -o $@ $<
build/sim/%.o build/sim/%.d: src/sim/%.c | build/sim
	$(COMPILE.c) -o $@ $<

%: %.o
	$(LINK.c) -o $@ $^ $(LDLIBS)

clean:
	rm -rf build/

# The `clobber` rule cleans up generated code, too.
clobber: clean
	rm -f coeffs_*.h sinetable_*.h

# The ADC probe: a program the size of the datasheet's single-conversion recipe
# and nothing more, run twice under the pack's own model of the part, once per
# stimulus value. Its claim is the measured one: the conversion completes there,
# the DAC's digital cell answers the stimulus, and the model's own conversion
# answers the result cell with zero, so the 10-bit reading the probe prints
# comes from the interface's own write of the scaled stimulus, two stimuli
# giving two different nonzero readings. scripts/probe-adc.sh builds it,
# harvests the addresses the runner needs, prints the cells the model answers,
# and says skip when the AVR compiler, the toolchain image or the harness's
# unpacked library is missing, which is what keeps it out of the ordinary
# test path.
probe-adc: probes/adc-demo.elf
	@scripts/probe-adc.sh

probes/adc-demo.elf: probes/adc-demo.c
	@scripts/probe-adc.sh --build-only

.PHONY: probe-adc
