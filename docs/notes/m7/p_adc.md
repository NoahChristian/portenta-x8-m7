# Notes on `m7/src/p_adc.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Pins, sequences and skew

The module reports the reading through IIO unchanged, so the width chosen here
is the width a reader sees: 16 bits, full scale 65535.

**Which pin is which channel.** The input order is the board's: channel 0 is the
pin the carrier labels A0, and so on. Each pin is wired to a specific
converter input on this part, so the table below is a fact about the silicon
(ST's datasheet, pin definitions) and the board (the pinout's A0..A7), not a
choice:

```
ch  pin   converter input
0   PF11  ADC1 INP2
1   PA6   ADC2 INP3      (also reachable from ADC1; ADC2 is used so the
2   PF13  ADC2 INP2       two converters split the load four and one)
3   PB1   ADC2 INP5
4   PC4   ADC2 INP4
5   PF7   ADC3 INP3
6   PF9   ADC3 INP2
7   PF5   ADC3 INP4
```

**One set is three conversions**, not eight. Each converter takes its own channels
in one sequence, and a sequence returns them in **ascending channel number**, not
in the order the table lists them - so the `slot` column in the source is
where in its converter's result each input lands. Getting that wrong swaps
inputs silently: every value is a real reading, of the wrong pin.

**Not simultaneous.** The three converters are started one after another, so the
inputs of one set are a few microseconds apart. The block format has a
reserved byte for exactly this kind of change and it is not used yet:
shared/acq.h assumes a simultaneous converter, and this one is not that. At a
1 ms set interval the skew is under 1% of a set.
