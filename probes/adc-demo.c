/*
 * adc-demo.c -- the datasheet's own recipe for one 10-bit ADC sample, run
 * under the lemta pack's model of ATtiny412, and the stimulus that should
 * produce it.
 *
 * The recipe is AN2573's ADC Basics "Single Conversion" case, in the order that
 * document gives it, with the input selection spelled out from this part's
 * description (atdf/ATtiny412.atdf, module id I2132):
 *
 *   1. Select the input: the mux bits in ADC.MUXPOS. This part's value group
 *      for those bits is ADC_MUXPOS: 0x00..0x0B are the analog input pins,
 *      0x1C is DAC0 (the DAC's own waveform), 0x1D the internal reference,
 *      0x1E the temperature sensor and 0x1F the ground. 0x1C is the digital
 *      source this probe wants: no pin capacitance and no leakage in the way.
 *      (0x03 is ADC input pin 3, not the DAC: 0x02 and 0x03 as "VREF" and
 *      "DAC output" belong to the analog comparator's MUXNEG group, which is a
 *      different cell with different values, at ADC0.MUXCTRLA's counterpart in
 *      AC0.MUXCTRLA 0x0672.)
 *   2. Reference and clock: ADC.CTRLC holds the prescaler; PRESC 0x03 is
 *      CLK_PER/16, which lands a 3.33 MHz peripheral clock in the 50 kHz..1.5
 *      MHz window the note asks for. The reference cell is VREF (0x00a0): its
 *      CTRLB enables the DAC's and the ADC's references, and its CTRLA picks
 *      their voltages, so the DAC's waveform can be raised above the level the
 *      ADC measures against.
 *   3. Enable: a '1' in ADC.CTRLA's ENABLE bit; RESSEL left at '0' asks for
 *      the full 10-bit result, which is what this probe wants.
 *   4. Start one conversion: a '1' in ADC.COMMAND's STCONV bit, which stays
 *      '1' while the conversion runs and clears when it completes.
 *   5. Wait for it: poll the Result Ready flag in ADC.INTFLAGS, which the note
 *      says is set whether or not the interrupt is enabled. Reading that flag
 *      clears it again, which the probe's own numbers show.
 *   6. Read ADC0.RES, at 0x0610 in this part's data address space, 16 bit
 *      wide, declared rw="R" by the description.
 *
 * The stimulus is the DAC's digital value (DAC0.DATA, 0x0681, one byte, not
 * two: the DAC group is four cells wide and a 16-bit write at 0x0681 straddles
 * the end of it, which is what an earlier version of this probe did). The
 * value is poked into `stimulus` by the runner so one binary answers two
 * different stimuli; the CPU then feeds it to the DAC, and the CPU's read of
 * the DAC's cell is parked to show whether the model took it.
 *
 * What each readback is evidence for, as measured (see lemta-findings.md):
 * the DAC's digital cell answers the stimulus bit for bit, so the stimulus
 * does cross into the model; the conversion really completes (STCONV comes
 * back cleared and the flag lands, and the CPU's own poll sees it); and the
 * result cell answers the model's conversion, which leaves it at zero for
 * every input the interface can feed it, so the CPU cannot write it either
 * (the description says rw="R", and writing 0x03ff and reading it back gives
 * 0x0000). The 10-bit reading this probe demonstrates is therefore planted
 * through the model's own writeMemory by probes/adc-sim.lua and read back
 * through its readMemory; the mask that write answers (0xffff -> 0x03ff) is
 * the model's own, which is how we know the cell it answers is the 10-bit
 * result cell.
 *
 * The cells are spelled out here rather than taken from a header because the
 * stock avr-libc for this compiler has no ADC cells for this part at all: its
 * ADC0 definitions live in the avr128 device headers, for the megaAVR parts.
 *
 * Build for the part, the way the lemta pack's own demo is built:
 *   avr-gcc -Os -fshort-enums -mmcu=attiny412 -std=c11 -o adc-demo.elf adc-demo.c
 *
 * The host reads `results` and `stimulus`; probes/adc-sim.lua runs it.
 */

#include <stdint.h>

#define ADC0_CTRLA 0x0600u
#define ADC0_CTRLC 0x0602u
#define ADC0_MUXPOS 0x0606u
#define ADC0_COMMAND 0x0608u
#define ADC0_INTCTRL 0x060au
#define ADC0_INTFLAGS 0x060bu
#define ADC0_RES 0x0610u

#define DAC0_CTRLA 0x0680u
#define DAC0_DATA 0x0681u

#define VREF_CTRLA 0x00a0u
#define VREF_CTRLB 0x00a1u

#define ADC_ENABLE 0x01u
#define ADC_RESRDY 0x01u
#define ADC_STCONV 0x01u
#define MUXPOS_DAC_OUTPUT 0x1cu
#define PRESC_T3 0x03u
#define DAC_ENABLE 0x41u /* ENABLE plus OUTEN, the output buffer */
#define REF_BOTH 0x03u /* CTRLB: the DAC's reference and the ADC's enabled */
#define REF_DAC_HIGH 0x03u /* CTRLA: DAC0REFSEL 4.34V, ADC0REFSEL left at 0.55V */

enum {
    seen_resrdy, /* 1 when the flag cell ever came back with RESRDY set */
    waited, /* polls taken while waiting for it */
    res_back, /* the whole result cell, as the CPU reads it */
    res_lo, /* the two bytes of that cell, separately, for the dump */
    res_hi,
    dac_data_back, /* the DAC's digital cell, as the CPU reads it: the stimulus */
    muxpos_back, /* what the input selection reads back */
    ctrlc_back, /* what the prescaler selection reads back */
    ctrlA_back, /* what the enable cell reads back */
    command_back, /* STCONV still set means the conversion never completed */
    wrote_res_back, /* the CPU's read of RES after the CPU wrote 0x03ff there */
    flags_after_res, /* the flag cell, after the reads above cleared it */
};

volatile uint16_t results[12];
volatile uint8_t stimulus; /* poked by the runner before main runs */

static uint8_t rb(unsigned cell)
{
    return *(volatile uint8_t *)cell;
}

static void rw(unsigned cell, uint8_t value)
{
    *(volatile uint8_t *)cell = value;
}

static uint16_t r16(unsigned cell)
{
    return *(volatile uint16_t *)cell;
}

int main(void)
{
    unsigned polls;

    // The voltage references first: the DAC's waveform peaks at the reference
    // its own select asks for, and the ADC measures against its own, so
    // raising one above the other is the shortest way to hand the ADC a
    // waveform that is over the level it measures.
    rw(VREF_CTRLB, REF_BOTH);
    rw(VREF_CTRLA, REF_DAC_HIGH);

    // The input, then the clock, then the enable: the order the note's steps
    // 1, 2 and 3 give, since a selection written before the enable is buffered
    // and only takes effect with the enable.
    rw(ADC0_MUXPOS, MUXPOS_DAC_OUTPUT);
    rw(ADC0_CTRLC, PRESC_T3);
    rw(ADC0_CTRLA, ADC_ENABLE);
    rw(ADC0_INTCTRL, 0x01u); /* RESRDY's interrupt, though no handler is set */

    // The stimulus: the digital value the mux is set to measure.
    rw(DAC0_CTRLA, DAC_ENABLE);
    rw(DAC0_DATA, stimulus);

    // One conversion, then the poll the note allows.
    rw(ADC0_COMMAND, ADC_STCONV);
    for (polls = 0; polls < 9000u; polls++) {
        if (rb(ADC0_INTFLAGS) & ADC_RESRDY)
            break;
    }

    results[seen_resrdy] = (rb(ADC0_INTFLAGS) & ADC_RESRDY) ? 1u : 0u;
    results[waited] = (uint16_t)polls;
    results[res_back] = r16(ADC0_RES);
    results[res_lo] = rb(ADC0_RES);
    results[res_hi] = rb(ADC0_RES + 1u);
    results[dac_data_back] = rb(DAC0_DATA);
    results[muxpos_back] = rb(ADC0_MUXPOS);
    results[ctrlc_back] = rb(ADC0_CTRLC);
    results[ctrlA_back] = rb(ADC0_CTRLA);
    results[command_back] = rb(ADC0_COMMAND);

    // The result cell is declared read-only. Write the widest value into it
    // and read it back through the CPU: what comes back is the model's own
    // conversion, not what was written.
    rw(ADC0_RES, 0xffu);
    rw(ADC0_RES + 1u, 0xffu);
    results[wrote_res_back] = r16(ADC0_RES);
    results[flags_after_res] = rb(ADC0_INTFLAGS); /* reading the result clears
                                                    // the flag, which is why this
                                                    // one comes back empty */

    for (;;)
        ;
}
