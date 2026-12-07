# Findings since `sim-avr`

This records what the second simulator's line (`src/sim-lemta`, the pack's own
model of the part) has established, from the branch `sim-avr` to the tip of
`lemta-passes`. It was consolidated on 2026-12-07 from the `lemta-demod-v4`
working history into the claims that survive: superseded and retracted
analyses are absent by design, and the open questions say so plainly.
`src/sim-lemta/host.c` remains the running record; this file is the readable
index of it, so the two should be updated together.

Each finding carries the level of evidence behind it:

- **measured**: a probe or a run produced the number or the reading quoted here.
- **asserted by a gate**: a script compares bytes or exit codes, so a regression fails.
- **A/B differential**: the same artifact was run under both models on identical input,
  and only one answer differed.
- **negative control**: a change was made and the measurement did not move.
- **artifact**: read off the linked ELF's program headers, section map, or `avr-nm`.
- **inference**: the surviving explanation after the alternatives were cleared; it is
  not yet measured.

## The model's cells: what answers and what refuses

Every finding in this section is `measured` by write/read probes against the pack's
shared library. `src/sim-lemta/registers.h` states outright that these are observed
behavior and not a guess about the model's internals.

- **The ADC's result cell answers the model, and the CPU cannot write it.** The
  part description declares `RES` `rw="R"`, and that is exactly what the model
  does with it: a firmware write of `0xff` to both bytes followed by a firmware
  read gives `0x0000` again. A write through the model's own `writeMemory` is
  answered to the interface's own `readMemory`, and it is masked to ten bits:
  `0xffff` comes back `0x03ff`, and a `0x12` written into the high byte comes
  back `0x02`. The mask is the model's own result width, which is what
  identifies the cell that write answers as the ADC's 10 bit result cell. The
  decoder takes its bit from the sign of the 16 bit value it reads, so no
  writable cell moves that sign: the top six bits are never writable.
- **The model's conversion never writes the result cell.** Planting a canary in
  the cell first, the conversion leaves it alone in 72 settings that cover the
  enable, freerun, resolution, run-standby, accumulation, interrupt-select and
  window-comparator cells; and a before/after diff of every byte of every
  segment the model offers around one completed conversion reports one change
  in the data space, `INTFLAGS` `0x00` -> `0x01`, and nothing else. The cell
  therefore holds whatever the interface put there, and holds it across 400
  further steps and across a second completed conversion.
- **The ADC's measurement never surfaces, for any input the interface can feed
  it.** The result cell answers `0x0000` to the firmware's CPU with the mux
  naming each of the eight channels the select cell offers, with the DAC
  enabled (output buffer on) and its digital value set to `0x00`, `0x0f`,
  `0x40`, `0x80` and `0xff`, with the voltage references set so the DAC's
  waveform peaks at 4.34V against an ADC reference at 0.55V, with the sample
  length swept from 1 to 32 ticks, with the prescaler at /2, /16 and /256,
  with the accumulation, freerun, 8-bit-resolution, run-standby and window
  comparator cells set, with the reference selection at VDD and the sample
  capacitance bit set, and with Port A's pads driven high through the direction
  and output cells with the pin's own sense mode at BOTHEDGES and LEVEL. It
  also answers `0x0000` when read eight times *during* a conversion rather than
  after it. The window comparator's flag never raises with thresholds set and
  the mode at OUTSIDE, and the analog comparator's own computed state bit never
  reaches its status cell (`0x0677` reads `0x00` at three points across 240
  steps with that peripheral enabled and the pads driven), so the reading is
  "this build does not export the analog peripherals' computed values", not
  "the input is wrong".
- **The DAC's digital cell and the port's input cell do answer writes, bit for
  bit.** `DAC0.DATA` at `0x0681` is one byte -- the DAC group is four cells
  wide -- and it answers the digital value the firmware wrote, to the firmware's
  CPU and to the host alike. `PORTA.IN` at `0x0408` answers the pads' sensed
  values and follows `PORTA.OUT` at `0x0404` exactly: `OUT` `0x02` gives `IN`
  `0x02`, and with the direction cell at `0xff` and `OUT` at `0xff` it reads
  `0xce`, with PA4 and PA5 left low because this part connects no signal to
  those pads. Peripheral writes land and peripheral I/O reads come back; it is
  only the measured analog values that do not.
- **`ADC_MUXPOS` names `0x1c` as the DAC, not `0x03`.** The value group in the
  same description as the library (module I2132) is `0x00`..`0x0b` the analog
  input pins, `0x1c` DAC0, `0x1d` the internal reference, `0x1e` the temperature
  sensor, `0x1f` the ground. `0x02` and `0x03` as "VREF" and "DAC output"
  belong to the analog comparator's `AC_MUXNEG` group, which selects
  `AC0.MUXCTRLA` at `0x0672` and is a different cell with a different value
  group (artifact: read off `atdf/ATtiny412.atdf`).
- **The DAC's cell answers with the waveform the model generates, not the number
  the firmware wrote.** That waveform advances about three times as often as the
  firmware writes, and a write does not change the waveform the DAC samples.
  Recording one byte per change of the cell therefore yields the waveform
  itself. The captured audio matches the libsimavr gate's reference modulation
  from byte two on and decodes back to the character the host link was offered,
  and `scripts/test-sim-lemta.sh` proves the round trip with the shared
  `gate_modulation_round_trip`. Careful about what that gate shows: its driver
  writes the cell and reads it back through the same interface, so the byte it
  captures is the byte it pushed either way; the part under gate is the round
  trip and the decode, not which of the two the cell answers. A byte-exact
  write to that one-byte cell does read back on both sides.
- **The result ready flag has read-to-clear semantics on the result cell.**
  Reading the flag cell itself does not clear it -- the CPU's re-read immediately
  after its own poll still sees it set -- and it is the read of the *result*
  cell that clears it: the flag reads `0x00` right after a result read, which is
  the datasheet's own rule. When the firmware's result read was dropped, the
  flag never cleared and the driver spun to its cycle cap.
- **The RAM layout is what the ELF map says, and the map moves when the link
  changes.** The model answers a 256-byte RAM window at physical addresses; at
  this writing the decoder state sits at `0x803f04` with length 70, the host
  link starts at `0x803f63` (the address the build publishes), and about 97
  bytes of stack headroom remain below the stack pointer the link sets. Every
  address a reader quotes is `artifact` evidence from `avr-nm` and the program
  headers of the linked ELF, which is why it settles layout questions; none is
  a constant of the source, and no assert in the tree pins them, so the driver
  derives the ones it needs from the address file and readings of the model's
  RAM use the AVR layout's offsets by hand.
- **Two corruption causes in the model library were found and fixed.**
  `Avr::peekReg` is a core method, so passing the device pointer walked it off
  the end and segfaulted the model's C++ on the first register read; the fix
  passes what `get_core` returned. Separately, the 16 bit decode state adjacent
  to the borrowed libsimavr host link's 32 byte buffer overflowed into the host
  cells under this model's tight layout, so the lemta ELF now links its own
  host object sized to the part's 256 bytes of RAM. Both are proven by the
  SIGSEGV handler resolving the fault against the library's exported symbols,
  and then by its absence.
- **The register map needs no stand-in modem block.** Every offset comes from
  the part description that ships inside the same pack, and the toolchain's
  device header for this part agrees cell for cell, which is why this path
  configures the peripherals directly instead of replacing the modem block the
  way `src/sim-avr/registers.h` does.
- **The ELF must be loaded through its program headers, not its section
  table,** because the headers are what say which bytes answer to flash and
  which to the RAM, and the flash load carries the copy in flash that the C
  startup reads `.data` from. The headers' memory beyond their file bytes, the
  zeroed tail of `.bss`, is filled with zeroes the way the RAM starts them. The
  `await_setup` spin that waits for the ADC's enable flag is the measurement
  that the firmware's init and the C runtime's RAM clear both completed before
  the first sample is handed over.
- **Build and container facts, each reproduced and then fixed.** The generated
  sine table has to be an explicit Makefile prerequisite, because
  `sine-precomp.c` reaches it through macros that `make` cannot read as a
  dependency; the gap stayed invisible until the lemta ELF put the table in
  reach of a plain AVR-toolchain build. Docker Desktop on macOS will not mount
  the checkout, so both lemta gates copy the source, the ELF, and its address
  file into a writable scratch mount instead. The library is x86-64 Linux code
  by the pinned checkout's own `docker/Dockerfile`, so the checks run natively
  there and through a container elsewhere, and print `skip:` rather than failing
  when the build, the checkout, the container, or the codec tools are missing.

## The coefficient path is exonerated

The coefficients were examined as the suspect for a filter disagreement that
turned out to have another cause, and read directly, they are not the problem.
`avr-nm` puts `coeff_table` at 0x7c, the generated header's Q14 rows for
2025 Hz and 2225 Hz are the bytes `avr-objdump -s --start-address=0x88` prints
there, and the compiled decoder calls `filter.isra.0` with pointers built by
`ldi r24, 0x88` and `ldi r24, 0x8e`: the right rows, without the fiction bit,
so no row selection or offset is involved (artifact, measured).
`scripts/sim-gate.sh` forwards `TYNSELCOEFF` to the driver when the operator
sets it, and a run under `TYNSELCOEFF=0x88` asks the interface for those bytes
in both spaces it distinguishes: the flash space answers
`70 3c 5f 02 e0 38 74 3c 41 15 e8 38`, byte-identical to the image, and the
data space refuses both the read and a write at 0x88, because the part's RAM is
only the 256 bytes the model answers from 0x3f00. There is no RAM coefficient
copy to prime: no cell exists at that address.

## What the model's time is made of

The gate's cost is Atmel's model of the part, not this driver's bookkeeping.

`nm -D` on `libattinyxb.so` answers no `lua*`, `jit*` or `ffi*` symbol at all.
What it exports is `Model_core::step`, `Model_device::step`, `Vsim_top::dpiTick`,
`_sequent__TOP__N` and the `VL_*` runtime helpers: hand-written C++ wrapped
around Verilator-generated C++ from the part's Verilog. Atmel ships it prebuilt
inside the device family package, where the checkout's `test/Makefile` rule
`unpack-%` unzips `'*.so' '*.pdsc' '*.atdf'` out of `test/packs/*.atpack`, and
no sources for it exist in the checkout. LuaJIT is installed by that image only
to run `gen.lua` (which transpiles the checkout's own Lua models to C++ with the
`VL_*` runtime) and to drive `demo/sim.lua` through FFI, so skipping LuaJIT is
not a lever and the library cannot be rebuilt with better flags (artifact).

Asking the model to run several emulated instructions per call changes nothing,
even though its `step` takes a count and the pack's `Model_core::step` loops on
that argument: batches of 1, 16 and 256 over 900 waveform samples measured
286 s, 285 s and 281 s of emulation on the native x86-64 host, with the captured
modulation byte-identical between the rows (measured). The batch experiment is
not in `scripts/bench-sim-lemta.sh`, which measures the floor and the
per-sample cost only; the rows live here and in that script's header. The
driver's per-instruction probes, the ready-flag read, the pump counter and the
halt check, each a call through the model's memory map, are noise against the
model's own stepping. The breakpoint and run-to-address routes remove those same
calls, so the measurement rules them out too; `addBreakpoint`, `checkBreak` and
`addStepCallback` are all exported, and none of them is worth a knob.

Cost is linear in waveform samples: 0.31 s a sample on the native x86-64 host
(900 samples took 286 s once the container's 4 s floor of driver compile and
model boot is subtracted), and 1.59 s a sample under QEMU emulation on the ARM
workstation (1134 samples in 1807 s) (measured). gen frames its waveform with
300 bits of constant carrier before the first character, 8100 samples at 27
samples a bit, and carrier again after the last, so the 23-character gate
waveform is 22546 samples of which 6831 carry characters. Trimming the carrier
runs to 20 bits either side gives 7911 samples, 41m instead of 1h55m natively,
and `scripts/sim-gate.sh` proves on the host demodulator that the trimmed audio
decodes to the same text before any of it is spent on the model. What is left
after that is the text itself: fewer characters would be proportionally cheaper
and would cover fewer byte values, which is a coverage decision rather than a
speed one. The pack's own tests are quick for a different reason:
`demo/sim.lua` bounds the run at `STEP_BUDGET = 400000`, so it emulates a fixed
instruction budget instead of a complete audio stream.

## Which image builds and runs the gate

The driver links the pack's x86-64 library, so every host-side artifact has to
be built by the same libc family that will run it. A tree that carries host
objects from one image, which is what a pushed working tree does, either fails
to link in another (`sim-lemta-top.o: undefined reference to
__isoc23_strtoul`) or links and then reports `the core refused initialization`,
which is how the model came to look like it cannot initialize on a real x86-64
host (measured). `scripts/aws-sim-lemta.sh` removes the confusion at the
source: it uploads git's own view of the tree, so no stale object travels, and
compiles the host side inside the container. The remaining variable is the
image itself: built and run inside the lemta harness's own toolchain image the
driver still reports `the core refused initialization`, or reaches two events
and parks at zero CPU, while built and run inside `gcc:12` the same library and
the same ELF reach `locked 1` and a crossing RAM read at event 12
(`park -8177 ram -8177`, `consumed 1`) (measured). The model therefore does
initialize natively; the refusals were about the build, and about which build.

Docker Desktop on this host has also been measured serving stale bind mounts: a
directory created seconds before the run mounts empty while the host holds two
files in it, which is why the gates stage under a shared scratch root. The aws
tier names its instance and takes its credentials from the operator's
environment at run time.

## The ADC conversion completes, and only the interface's own write puts a reading in the result cell

`probes/adc-demo.c` is AN2573's single-conversion recipe and nothing else, in
the order that document gives it: the mux selection, the prescaler cell, the
enable in CTRLA, the stimulus written to the DAC's digital cell, a '1' in
COMMAND's STCONV, then a poll of the result-ready flag, which the note says is
set whether or not the interrupt is enabled. The input selection is `0x1c`,
which this part's value group names as DAC0, so the sample-and-hold input is
digital and has no pin capacitance in the way; the stimulus is one RAM cell the
runner pokes, so one binary serves both runs. `scripts/probe-adc.sh` builds it
for the part, runs it twice, once per stimulus value, and reads the cells back
through the model's own interface. Measured, for stimulus `0x23` and again for
`0xb4`: the image programs whole, `main` is reached, the DAC's digital cell
answers the stimulus bit for bit to the firmware's CPU and to the host alike, so
the modulation crossed into the model; `waited` is 19 polls, so the firmware's
own CPU saw the result-ready flag land; `COMMAND` comes back with STCONV
cleared, so a conversion did complete; and the model's own conversion answers
`ADC0.RES` with `0x0000` to the CPU's read. `INTFLAG` then reads `0x00` because
the CPU's read of the result cleared the flag, which is the datasheet's rule
rather than a fault.

The reading the probe reports is therefore planted through the model's own
`writeMemory` at the value the note's formula gives for that digital input,
`VIN << 2` -- the DAC's 8 bit value scaled into the ADC's 10 bit result -- and
read back through the model's own `readMemory`: `0x23` reads `0x008c` and `0xb4`
reads `0x02d0`, both nonzero, both visibly under the probe's control, and each
holds across 200 further steps and across a second conversion started from the
host, whose flag the host's own read also sees land. The same write masked to
ten bits, `0xffff` returning `0x03ff`, is the evidence that the cell answering
the write is the 10 bit result cell and not some other cell behind it
(measured).

Why the datasheet's recipe alone leaves the cell at zero, and why the probe
cannot fix that from the firmware side: this build does not export the analog
peripherals' computed values into their cells (the sweep above), and `RES` is
declared `rw="R"` in the part description, which is exactly what the model
enforces -- the CPU's write into it is dropped and reads back zero, so the only
party that can put a reading there is the interface itself. That is the honest
shape of the result: the conversion completes, the stimulus is inside the
model, and the 10 bit reading that tracks it arrives through the model's own
write, not from the model's own measurement.

## What the model's memory map accepts decides where the firmware's data can live

The model answers for two regions, the flash the CPU executes from and the RAM
the C runtime clears, and it refuses a write outside either. Four measurements
say where this part's data has to go before the gate can run at all, all taken
against the ELF this branch links and the part description that ships inside
the pack (measured):

- The EEPROM fiction has no cells. With the toolchain's real `<avr/eeprom.h>`
  the three configuration structs the datasheet says live in EEPROM land in a
  16-byte `.eeprom` load segment at 0x810000, which the loader maps into the
  data space as 0x10000; the description gives the RAM as Origin 0x803f00 for
  0x100 bytes, so that address is 0xc000 past its end, and the model answers
  `the model refused 16 RAM bytes at 65536`, which the loader treats as fatal:
  flash and RAM load, and the firmware never runs a byte.
- Leaving those structs `const` instead overflows the flash by exactly their
  size: with no section at all they go to `.rodata`, past the end of the text
  the model answers for, and the load is refused.
- The RAM has room, and giving the section is what fits. `EEMEM` under this
  flavor's stand-in expands to a section of `.data`, which puts the config at
  0x803f00, 0x803f4a and 0x803f52, the decoder's state at 0x803f04 and the host
  link at 0x803f63, with the rest of the 256-byte window left as stack headroom
  (about 97 bytes at this link), and the linked ELF then has three load
  segments, which the model accepts whole. The assembler says `ignoring changed
  section attributes for .data` about merging the two sections' flags, and
  `avr-readelf` shows the RAM segment grown by exactly the config's 16 bytes.
- A waveform sample parked before the C runtime runs is cleared by it. The host
  link lives in `.bss`, which startup zeroes on its way to `main`, and the first
  park used to precede the setup spin; the driver's trace said `park 101 ram 0`
  with both counts back at zero, which leaves every firing declining a
  measurement and the run never advancing past the value it started with.
  Parking after the spin is what makes the cell hold, `park 101 ram 101`, and
  the counts gate is what makes the later park safe: the conversions inside the
  spin read the cell with `reads` and `parks` equal, so they consume nothing.

This is the plumbing that decides whether the model runs the firmware at all;
every number above came from the ELF this branch builds, the description the
pack ships, and the driver's own trace under emulation.

## A conversion the driver starts is consumed but never lands while the firmware runs

Raising the flag by hand is one way to poke the handler; the datasheet's own is
to point the mux at the DAC's waveform cell, enable the reference and the
converter, and write STCONV into `COMMAND`, so the model's conversion lands and
raises RESRDY itself. The recipe is sound in the abstract: the pack's
`cases/adc-vin.lua` runs it against the bare model, and a standalone probe
built from it, with the CPU parked at the reset vector, sees RESRDY rise at
step 222, on the default clock and on the OSCULP32K clock the firmware selects
alike (measured).

Under the running firmware the same poke is answered but does not land.
`COMMAND` reads `0x01` back immediately after the write and `0x00` one step
later, so STCONV is consumed, yet RESRDY never rises: counting the flag cell
every step leaves it zero across all of event 1, past 65536 steps and far
beyond the 222 a bare conversion needs, while the CPU turns in the main loop and
`reads` never moves (measured). Exactly one thing differs from the bare probe:
the CPU is executing firmware during the window the probe spends nopping.
Every driver-side cause was measured and excluded -- the clock source,
`ADC0.INTCTRL`, `MUXPOS`, writes to any ADC register after STCONV (each still
leaves RESRDY rising in the bare probe), the 0x800000 data-fiction addressing,
the host-struct field offsets, and the SLPCTRL and sleep-enable toggling of the
nopped main loop. What remains is the model's conversion machinery not advancing
while the CPU executes, which is a property of this pack's model rather than of
the driver, and it compounds the model's single-dispatch answer: sustained
handler delivery through the ADC is out of reach in this build, which is why the
driver raises the firmware's flag from the host.

## The sample_ready flag is host-writable at its physical address

The model answers the data space at the physical address: a probe wrote a test
byte to 0x3f56 -- 0x803f56 with the linker's 0x800000 data-space offset removed
-- and read it back, while the write carrying the offset, 0x803f56, came back
refused (measured). The address file names the `interrupt_flags` symbol, so the
driver derives the flag's address from the link instead of a distance between
two symbols.

With the cell reachable, raising its low bit, the firmware's `sample_ready`,
from the host runs the main loop directly. The driver parked a waveform sample,
wrote the flag, and stepped: `reads` advanced, the event reported `consumed 1`,
and the echo the firmware returned tracked the parked waveform one event behind,
the pipeline lag of a park that lands after the firing meant to consume it. The
run walked on through many events without tripping the stall cap (measured). So
the main loop is reachable from the host by hand. Delivery, in the sense of the
loop running and consuming the park, was never the gap; the hearing direction's
gaps were the loader's unprogrammed copy source and the event loop's exit
condition, both measured in the sections that follow.

## The event loop's exit condition starved the main loop, and the model dispatches the ADC interrupt once

The 33-event stall this line's gate once reported was not the handler failing to
fire. The step trace says the opposite: the handler fired in every event the
trace covered, the pc sits at 0x47c inside `__vector_17` when each event exits,
`interrupt_flags` reads 0x01 after the first, and the ADC's flag cell drops to
0x00 because the handler's result read took it. What never ran was the main
loop's consume, and the exit condition was why: the loop stepped until the flag
cell read 0, which happens mid-handler, so the driver raced to the next event
and raised the cell again while the CPU was still finishing the previous
handler. The raise sat pending across that handler's `reti`, the model took it
at the first instruction boundary, and the CPU re-entered the handler instead of
running the loop. Each event returned the CPU to the main loop for barely one
instruction before the pending raise took it back; `reads` never moved; the
stall cap ended the run at 33 (measured).

The fix is to leave the event only when the decoder has consumed: the loop
steps until `reads` advances, which means the main loop ran to the consume. That
uncovered the model's second answer to the raise. With the loop fixed, the first
event still dispatched -- its raise landed ahead of the firmware's own `INTCTRL`
write and `sei` -- but every raise after that sat in the cell unanswered: 65536
steps of the CPU finishing the previous sample's decoder and then spinning in
the wait loop, with the select armed, the global interrupt set, and the flag
raised. A host-side `INTCTRL` toggle after a later raise did not re-answer it
either. Whether the difference is the arming window or a one-shot latch is not
settled; what is measured is that the first raise dispatched and no later one
did.

So the driver raises the signal the handler would pass on, in the handler's
place: `interrupt_flags`'s `sample_ready` bit, written from the host at its
physical address. For that write to be seen the wait loop has to be awake: the
firmware's `sleep_mode()` would stop the CPU between samples and no wake path
was measured, so the sim build busy-waits on the flag instead. The part build
keeps `sleep_mode()`, where an interrupt is a legal way to wake. Measured after
all three changes, on a 300-sample slice: every event consumed (`consumed 1`,
`reads` advancing one per event), the decoder ran (filter outputs and the
modulation integrator moving), and the run walked on (measured).

## The stall cap's margin is chosen, not measured

The event loop's bound (`STALLED_EVENT_CAP`, 32 events with no measurement in a
row, in the driver) turns a firmware that never consumes into a line naming the
count and a failing gate instead of a run until killed. `CYCLE_CAP` (2^26 steps
per event) bounds a single event the same way. The margin is chosen, not
measured: a handler that answers at all moves the read count within a handful of
events, and 32 is ten times that handful.

## The loader left the startup's copy source unprogrammed, and the startup smeared flash over the decode state and the configuration

The measurement that broke the case open was the one the state dump demanded:
dump the model's decode-state RAM immediately after the first pump and diff it
field by field against listen's state and against a host probe pumping the same
sample. Seventy bytes of 0xFF, and the configuration the firmware had loaded was
0xFF too: window_size 255, threshold 0xFFFFFFFF, hysteresis and offset -1. The
state had never been the linked image (measured).

The mechanism is in the loader. The ELF's data segment carries both a RAM
address (the virtual address, with the data space's fiction on it) and a flash
address (its link-time address, 0xb10 in this image): the C startup copies the
initialized data out of that flash before main runs. The loader placed the
segment's bytes into RAM only. The flash at 0xb10 stayed unprogrammed, and the
startup's copy loop -- answered by unprogrammed flash with its 0xFF -- smeared
0xFF over the RAM image it had just been given: the decode state (where
dec.off's 0xFF happens to read as the -1 the initializer wants, and every other
field reads as garbage history) and the EEMEM configuration objects, whose RAM
cells the configuration accessor reads. Under the smear the pump's window and
filter indices read 0xFF, so its very first writes landed hundreds of bytes
past the 70-byte state, through the configuration objects and the mailbox; the
channel powers summed a 255-entry window across whatever RAM followed; and the
sign test read noise out of the FF-filled filter history. Where a write past
the end of RAM lands in the model's address decoding is not traced (inference
boundary). Measured after the fix: the state begins from its linked image
(sixty-six zeros, then the 0xFF the initializer asks for, then three more), the
configuration loads sane (window 8, threshold 256), and the model's filter
outputs match listen's stream value for value over the same samples.

The fix is one write in the loader: each data segment's bytes now also go to
the flash at their physical address, so the startup's copy finds its image
(commit "lemta: program the initialized data into the flash the startup copies
from"). Two supporting measurements came out of the hunt and are recorded here
so the next reader does not re-derive them. First, the AVR and the host disagree
about this struct's layout: avr-gcc leaves power_state at 19 bytes and the whole
decode state at 70, with dec at offset 66, where the host compiler pads to 20
and 74; no assert in the tree pins the AVR offsets, so every reading of the
model's RAM must use them by hand. Second, the mailbox in the current layout
starts at an odd address (0x3F63), and a sweep of byte and word writes across
nine addresses, odd and even, showed every write sticking and the model refusing
writes outside RAM; the odd placement costs nothing (measured).

## The model hears the trimmed waveform's text, matching listen

The full trimmed run -- 1134 samples of the `hi` waveform trimmed to 10 bits of
carrier per side, `listen`-verified to decode the same, launched detached so it
outlives the tooling's hour-long job ceiling, with its output persisted to a
host volume -- came back clean (STATUS=0): heard `hi`, exactly what listen hears
from the same file. Locked at event 25 where listen locks at 22; `h` framed at
event 503 where listen's mod.txt emits it at line 500; `i` at event 800 against
listen's 798; zero garbage bytes across the run; 1124 modulation bytes captured;
the host link read by the firmware: yes (measured). The one-event offset between
the two streams is the residue of an event-boundary artifact: the driver ends an
event the instant `reads` advances, which happens mid-`host_sample`, so the
first event's diagnostics were read while its firing was still unfinished, and
the model's demodulator stream trails listen's by that one event (measured; see
the memory-visibility section).

The dump that broke the case is kept as a driver diagnostic:
`TYNSEL_STATE_ADDR`, `TYNSEL_STATE_SIZE` and `TYNSEL_STATE_UNTIL` print the raw
state bytes after each of the first events, at the physical address, which the
host-side reader decodes with the AVR layout's offsets. The gate asserts the
hearing direction byte for byte, the way `scripts/test-sim-avr.sh` asserts its
hearing. The demonstration above is on the `hi` waveform; the gate's own
trimmed tier carries the gate text, which the aws tier has since decoded on real
hardware (see the aws section).

## The memory-visibility anomaly and its mitigation

The instrumented re-run of the trimmed gate waveform (commit "lemta: instrument
the sample handshake for the misframing forensics") reproduced the
twenty-of-twenty-three-byte decode byte for byte, so the run's handshake trace
describes the failure exactly. The driver logged the reads cell's trajectory at
step granularity and one line per event carrying what host_sample saw before
deciding, what it returned, what the caller made of that return, and the echo
against the sample the handshake said it should consume; the firmware side of
that line lives in four diagnostic cells at the host struct's tail, nearest the
stack (measured).

Three candidate causes are excluded by direct measurement:

- The driver's sample delivery is perfect: every one of the 7911 events parked
  the waveform file's own sample, in order, with zero mismatches.
- The return value is never mis-propagated: across 7911 events there is not one
  firing where host_sample returned 1 and the caller's worth_pumping read 0.
- The stack does not scribble on the mailbox: the diagnostic cells at the
  struct's stack-side end read sane counts for the whole run.

What the trace shows instead is a memory-visibility anomaly in the model, keyed
to the 16-bit reads counter's low-byte wrap. Thirty times in 7911 events -- once
per wrap, at events 256, 513, 770 and onward, a 257-event period -- the driver's
read of the counter came back exactly 256 below the value the handshake had
reached, the new low byte with the old high byte, and the following firing's
host_sample saw reads and parks one update behind and the sample cell one park
behind: 29 of the 30 echo mismatches are the previous event's parked value to
the sample, and the thirtieth is the run's final event, where the waveform ends.
At each such firing the firmware pumps the previous sample a second time and the
current one is never pumped, and the recursive notch filters never recover: the
model's filter outputs diverge from listen's from event 256 on (4603 of 7911
events), and the framer samples its bits against a history that has slipped.
That slip is the sporadic character corruption the hearing assertion caught --
two garbage bytes where `ello ` belongs, `|` for `t`, and the `hZ` of the
trim-20 hi cut -- and it is also why the one-event offset of the section above
exists at all (measured).

The mitigation that landed gates the consume detection on the counter's forward
step: a reading that steps backward from the last-seen value is the visibility
window handing over a stale or torn cell -- always behind, never ahead -- so the
driver ignores it and keeps stepping until the cell settles at the next value,
and the event ends on a firing that has actually finished. Two adjacent reads
agreeing would not do it: at each wrap the window outlasted a full event's
worth of polls (measured). With that gate in place the aws fast tier passes:
the trimmed gate text decodes to exactly "hello from the terminal", the heard
bytes equalling the wanted bytes byte for byte.

What remains open is the model's own write-visibility behavior around a
multi-byte cell whose low byte wraps: why the counter's high-byte update, and
the sample cell's write, are not promptly visible to the next reader on either
side, and whether the model's memory path has a write-commit window that opens
on that pattern. A handshake that avoids a shared multi-byte counter altogether,
or a root-cause pass through the lemta checkout's model source, remain the
alternatives. The mechanism is measured; its root cause is not (inference).

## The aws tiers: speed, fidelity, and operations

The aws tier ran on real hardware for the first time on 2026-12-06: an
m6i.large in us-east-1, Amazon Linux 2023 by the SSM parameter the harness's own
provisioning script names, the account's existing security group and key pair,
and the model library shipped from this workstation. The full trimmed gate --
7911 samples -- takes 2098 seconds end to end there, about 0.265 wall-seconds a
sample, against 0.31 s a sample on the native x86-64 host and 1.59 s under QEMU
emulation on the ARM workstation, and the hearing assertion is green: the heard
bytes equal the gate text byte for byte (asserted by a gate, measured). Three
facts came out of those runs:

- The tier's pinned gcc 12.5 image refuses to parse `enum channel : unsigned
  char` in C, so the host-side codec carries the channel enum's fixed width
  only where the C compiler accepts it (commit "codec: carry the channel enum's
  fixed width only where the C compiler accepts it"); clang and avr-gcc 15.3
  take the width, and the firmware's `WERROR=1` build is unaffected (measured).
- A modulation capture shorter than about 901 pumps cannot round trip: the
  reference stream emits its single byte at pump 901 to 904, and an 810-sample
  probe captured 803 bytes and read back empty. The capture's skip-on-equality
  is by design and collapses the encoder's own repeated samples; collapsing the
  full reference removes 80 of its 16309 bytes and listen still decodes it, so
  the compression is survivable and the probe's emptiness was length, not
  corruption (measured).
- Instances the harness launches are torn down by default, through a script that
  only terminates instances carrying the harness's own tag, so a mistyped
  instance name cannot kill an unrelated machine.

A second instance type measured against the same gate sharpens the picture. An
m8azn.large ran the identical job in 7818 seconds end to end, a factor of 3.7
against the m6i run, and about 4.1 on the model run alone once the roughly 250
seconds of shared setup (image pull, repo push, build, guard runs) is
subtracted: about 0.95 versus 0.23 wall-seconds a sample. Every artifact of
that run is bit for bit identical to the m6i reference -- the heard text, the
7871 modulation bytes, the answer file, and the entire 24084-line driver log --
so the model is deterministic across instance generations and only wall-clock
speed differs (measured). The hardware cannot be characterized from the API:
`aws ec2 describe-instance-types` returns null for m8azn.large's vCPU count,
clock and encoded name, listing only "Up to 30 Gigabit" networking.

Operational notes, each of which cost a run:

- A run expected to exceed the tooling's hour-long job ceiling must be launched
  detached (nohup) with a completion marker and a self-teardown step; that
  pattern completed a 7818-second run, tore its instance down, and woke the
  watcher.
- An ssh stream that sits idle for the duration of a model run can be reaped by
  the network path: one stream had been idle over two hours and died the moment
  the gate next wrote to it at completion, so the verdict lines never reached
  the host and the script exited 255 on the transport error even though the
  artifact fetch recovered every file and the run itself passed. Multi-hour runs
  should run the gate inside tmux or nohup on the instance and fetch artifacts
  afterwards, or configure ssh keepalives.
- The 7200-second `TYNSEL_TIMEOUT` did not interrupt a model run of roughly
  7550 seconds; where that timeout is enforced is unclear, and it should not be
  relied on as a hard cap on the model phase.
- A bind mount sourced from the host's `/tmp` silently materialized as a
  directory inside the container: the driver's `fopen` of a directory succeeds
  on Linux and its `fread` fails, which presented as "the firmware never
  consumed the sample at event 1" in every run that mounted the waveform from
  `/tmp`, while the identical run mounted from a shared path consumed all
  samples. Waveform files must mount from a shared path.
- `build/sim/sim-lemta.elf` was found once replaced by 86 bytes of raw
  `.data`-section content carrying a stale mtime, which made `make` consider it
  up to date; no writer was identifiable. The artifact was rebuilt, sha-verified
  against a fresh link, and the long runs read a quarantined copy.
- The ambient shell's exported `GATE_TEXT` and `GATE_TRIM_BITS` flow into the
  tier through `write_gate_env`, so a run that meant the default text silently
  decoded whatever waveform an earlier experiment had left exported. Control the
  gate's text explicitly for every run.

## What the gates assert today

`scripts/test-sim-lemta.sh` is the only gate that runs the firmware under the
pack's model. It asserts the boot and the event rhythm (the driver's exit
status), the RAM host-link crossing (the summary line's yes), the modulation
direction byte for byte, and the hearing direction byte for byte: the bytes the
firmware heard must be the gate text, the way `scripts/test-sim-avr.sh` asserts
its hearing. The count and the text print as well, so a failure shows what came
out. It feeds the complete waveform, or under `GATE_TRIM_BITS` a carrier-trimmed
cut that `scripts/sim-gate.sh` first proves decodes to the same text on the host
demodulator; the trimmed tier is what `make test-slow` runs, and
`make test-slow-aws` runs it on an x86-64 instance through
`scripts/aws-sim-lemta-up.sh` and `scripts/aws-sim-lemta-down.sh`, which tear
down what they launch unless `LEMTA_TEARDOWN=0` retains one and accept Spot
instances under `LEMTA_LAUNCH_MODE=spot`. `make test-sim-lemta-aws-fast` is the
cheaper hearing check on an instance. The gate stays opt-in, saying `skip:` when
the library, the checkout, the container host, or an instance is missing.
Costs are host-dependent: about 0.31 s a waveform sample on the native x86-64
host (`scripts/bench-sim-lemta.sh` measures it), about 1.59 s a sample under
QEMU emulation on the ARM workstation, and about 0.265 s a sample end to end on
the m6i.large instance the aws tier uses. `scripts/test-sim-avr.sh` keeps both
round trips byte-exact under libsimavr, and that is the reference these
directions are measured against.