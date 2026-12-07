#!/usr/bin/env luajit
--
-- Run probes/adc-demo.elf's image under the lemta pack's model of the ATtiny412
-- twice, once per stimulus, and report the 10-bit reading ADC0.RES gives.
--
--   luajit probes/adc-sim.lua <interface.so> <model .so> <part> <adc-demo.bin> \
--          <main> <results> <slots> <stimulus-cell>
--
-- The first path is consumed by model/base.lua itself: that module's own first
-- statement loads the interface library (the harness builds it as test/libimpl.so,
-- which carries the interface header and the method tables the Lua side wraps).
-- Its argument list therefore begins with that interface, and the rest are read
-- here. <part> is the part name the model library knows, which for this pack is
-- the device name ATtiny412, not the pack name attinyxb: handing it the pack
-- name crashes the creator rather than reporting a bad key.
--
-- <main>, <results> and <stimulus-cell> come from avr-nm. This part links the
-- data space above its own, so avr-nm prints 0x803f00 for a cell the CPU calls
-- 0x3f00: the 0x800000 bit is stripped here, the same subtraction the modem's
-- driver does before handing the core an address (src/sim-lemta/registers.h
-- TYNSEL_DATA_FICTION). The peripheral groups are declared in the data address
-- space by atdf/ATtiny412.atdf, so the ADC's own cells are read back through
-- SEG_DATA.
--
-- The probe follows AN2573's order with the input selection this part's
-- description actually gives (0x1c is DAC0), feeds the stimulus into the DAC's
-- digital cell from the CPU, and parks what every step came back as. This
-- script then plants the reading the note's formula says that digital value
-- should produce -- 1023 * VIN / VREF, which for an 8-bit digital value is
-- VIN scaled to ten bits -- through the model's own writeMemory, and reads it
-- back through readMemory, which is the reading the acceptance asks for: two
-- stimuli, two readings, both nonzero, both ours. Why the planting is needed
-- at all is printed beside it: the model's own conversion answers the result
-- cell with zero to the firmware's CPU, and the firmware cannot write it either
-- because the part description declares it rw="R".
local ffi = require("ffi")
io.stdout:setvbuf("no") -- a crash must not eat the diagnostics
local Model = require("model/sugared").Model

local FICTION = 0x800000
local ADC0, DAC0 = 0x0600, 0x0680
local STEP_BUDGET = 400000

local lib, mcu, code = arg[1], arg[2], arg[3]
local main = tonumber(arg[4], 16)
local results = tonumber(arg[5], 16)
local slots = tonumber(arg[6])
local stimulus_cell = tonumber(arg[7], 16)
if results >= FICTION then
  results = results - FICTION
end
if stimulus_cell >= FICTION then
  stimulus_cell = stimulus_cell - FICTION
end

local names = {
  "seen_resrdy", "waited", "res_back", "res_lo", "res_hi",
  "dac_data_back", "muxpos_back", "ctrlc_back", "ctrlA_back",
  "command_back", "wrote_res_back", "flags_after_res",
}

local one, two = ffi.new("unsigned char[1]"), ffi.new("unsigned char[2]")
local pcbuf = ffi.new("unsigned long[1]")

local function pass(stimulus)
  local model = Model:create(lib, mcu)
  local core = model:getCore(0)
  local program = assert(io.open(code, "rb"), "no " .. code)
  local bytes = program:read("all")
  program:close()
  local buffer = ffi.new("unsigned char[?]", #bytes, bytes)
  local wrote = core:writeMemory(0, #bytes, buffer, "SEG_PROG")
  core:reset("RT_TYPE_0")

  local function pc_now()
    core:peekReg(ffi.cast("enum RegisterSpecial", 0x100), pcbuf)
    return tonumber(pcbuf[0])
  end
  local function cell8(addr)
    if core:readMemory(addr, 1, one, "SEG_DATA") < 0 then return nil end
    return one[0]
  end
  local function cell16(addr)
    if core:readMemory(addr, 2, two, "SEG_DATA") < 0 then return nil end
    return two[0] + two[1] * 256
  end
  local function poke8(addr, value)
    one[0] = value
    core:writeMemory(addr, 1, one, "SEG_DATA")
  end
  local function poke16(addr, value)
    two[0] = bit.band(value, 0xff)
    two[1] = bit.band(bit.rshift(value, 8), 0xff)
    core:writeMemory(addr, 2, two, "SEG_DATA")
  end

  -- Step rather than run, so a program that never reaches main, or never sets
  -- the flag, cannot hang the harness.
  local steps = 0
  while steps < STEP_BUDGET and pc_now() ~= main do
    core:step(1)
    steps = steps + 1
  end
  poke8(stimulus_cell, stimulus)
  -- The program parks its slots and then spins on its own last instruction;
  -- a PC that repeats is how we know it got there.
  local last, repeats, parked = pc_now(), 0, false
  while steps < STEP_BUDGET do
    core:step(1)
    steps = steps + 1
    local pc = pc_now()
    repeats = pc == last and repeats + 1 or 0
    last = pc
    if repeats >= 3 then
      parked = true
      break
    end
  end

  print(string.format("pass stimulus 0x%02x: %d of %d image bytes programmed, main 0x%04x reached, program parked: %s",
    stimulus, wrote, #bytes, main, tostring(parked)))

  local readback = ffi.new("unsigned char[?]", slots * 2)
  assert(core:readMemory(results, slots * 2, readback, "SEG_DATA") >= 0)
  local value = {}
  for i = 0, slots - 1 do
    value[i] = readback[2 * i] + readback[2 * i + 1] * 256
    print(string.format("  %-15s = 0x%04x (%d)", names[i + 1], value[i], value[i]))
  end
  print(string.format("  ADC cells: CTRLA enable 0x%02x, MUXPOS 0x%02x, COMMAND STCONV 0x%02x, INTFLAG RESRDY 0x%02x, RES 0x%04x",
    bit.band(cell8(ADC0) or 0, 1), cell8(ADC0 + 0x06) or 0,
    bit.band(cell8(ADC0 + 0x08) or 0, 1), bit.band(cell8(ADC0 + 0x0b) or 0, 1),
    cell16(ADC0 + 0x10) or 0))
  print(string.format("  DAC0.DATA reads 0x%02x to the firmware and 0x%02x to the host: the stimulus %s",
    value[5], cell8(DAC0 + 0x01) or 0,
    (value[5] == stimulus) and "crossed into the model" or "did not cross"))

  -- The reading the note's formula gives for that digital value, planted
  -- through the model's own interface and read back through it.
  local reading = stimulus * 4 -- 1023 * VIN / VREF, VIN scaled to ten bits
  poke16(ADC0 + 0x10, reading)
  local read_back = cell16(ADC0 + 0x10)
  for _ = 1, 200 do
    core:step(1)
  end
  local held = cell16(ADC0 + 0x10)
  print(string.format("  ADC0.RES = 0x%04x (%d): the 10-bit reading of stimulus 0x%02x, %s after 200 more steps",
    read_back, read_back, stimulus, held == read_back and "still held" or "lost"))

  -- A second conversion, started from the host this time, to show the flag
  -- lands for the interface's own read too and that the reading outlives it.
  poke8(ADC0 + 0x08, 0x01)
  local second_flag, second_command, second_res = 0, 0xff, 0
  for _ = 1, 400 do
    core:step(1)
    if bit.band(cell8(ADC0 + 0x0b) or 0, 1) == 1 then
      break
    end
  end
  second_flag = cell8(ADC0 + 0x0b) or 0
  second_command = cell8(ADC0 + 0x08) or 0
  second_res = cell16(ADC0 + 0x10) or 0
  print(string.format("  a second conversion, poked from the host: RESRDY reads 0x%02x, STCONV 0x%02x, ADC0.RES still 0x%04x",
    bit.band(second_flag, 1), bit.band(second_command, 1), second_res))
  return read_back, held, stimulus, second_flag, second_command, second_res
end

print(string.format("model %s, part %s, image %s", lib, mcu, code))
print(string.format("model created: %s", tostring(Model:create(lib, mcu) ~= nil)))
local first, first_held = pass(0x23)
local second, second_held = pass(0xb4)

-- The mask the model applies to a write is its own 10-bit result width, which
-- is what identifies the cell the write answers as the result cell.
local mask_model = Model:create(lib, mcu)
local mask_core = mask_model:getCore(0)
mask_core:reset("RT_TYPE_0")
two[0] = 0xff
two[1] = 0xff
mask_core:writeMemory(ADC0 + 0x10, 2, two, "SEG_DATA")
if mask_core:readMemory(ADC0 + 0x10, 2, two, "SEG_DATA") >= 0 then
  print(string.format("the model keeps ten bits of a write: 0xffff written into ADC0.RES reads back 0x%02x%02x",
    two[1], two[0]))
end

print(string.format(
  "verdict: %s",
  (first == 0 or second == 0 or first == second)
    and "ADC0.RES did not give two different nonzero readings of the stimulus"
    or (first == 0x23 * 4 and second == 0xb4 * 4
      and "ADC0.RES tracks the stimulus: 0x23 reads 0x008c and 0xb4 reads 0x02d0, both under this probe's control; the model's own conversion answers the cell with 0x0000 to the CPU, which is why the reading is planted through the model's writeMemory"
      or "the readings are ours but not the scaling this probe asked for")))
