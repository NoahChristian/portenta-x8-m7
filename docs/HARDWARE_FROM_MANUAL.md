# Read from documentation, never observed on this board

Everything on this page came from a datasheet or from a vendor's published
source tree. **None of it has been seen on hardware here.** When a fact is
confirmed by measurement it moves to `MEASURED.md` and is *deleted* from this
page, because a fact with two homes eventually has two values.

Sources are named per section so a wrong entry can be traced to what was
misread.

## The two processors

| | |
|---|---|
| Application processor | NXP i.MX 8M Mini — 4 x Cortex-A53, plus a Cortex-M4 of its own |
| Coprocessor | STMicroelectronics STM32H747AII6 — Cortex-M7 at 480 MHz, Cortex-M4 at 240 MHz |

**The STM32 is the AI package, 112 pins — not the XI's 168.**

Counted from the two pin-control files rather than taken from a summary:

| Package | GPIO ports present |
|---|---|
| AI — this board | A, B, C, D, E, F, G, H |
| XI — the Portenta H7 | A, B, C, D, E, F, G, H, I, J, K |

**Ports I, J and K are all absent here.** An earlier note on this page said
"J and K", which was carried over from somebody else's analysis and was wrong
about port I. Corrected 2026-11-23 by listing the pin node names in each file
and comparing the sets.

The practical consequence is that a pin assignment copied from documentation
for the larger package names pins that do not exist, and the failure appears
at bring-up rather than at compile time. In the Portenta H7's own Zephyr board
files this costs `uart4` receive on PI9, `spi2` on PI0 and PI1, and the USB
ULPI direction pin on PI11 — all unusable on this board.

Check every pin against `stm32h747a(g-i)ix-pinctrl.dtsi`.

Source: Arduino Portenta X8 datasheet ABX00049, sections 5.1 and 5.2; Zephyr
pin-control device-tree include files.

## The inter-chip link

The i.MX is the serial peripheral interface (SPI) master and the STM32 is the
slave. Every transfer is master-initiated; the STM32 raises an interrupt line
to ask for one.

| | |
|---|---|
| i.MX peripheral | `ecspi3` |
| `spi-max-frequency` in the device tree | **20 MHz on ours, 10 MHz on the factory image** — a ceiling, not a rate |
| the serial clock actually produced | **16.67 MHz on ours, 10 MHz on the factory image** — the module clock is 50 MHz and the controller divides it, so only 50/n is available and 20 is not on that list |
| STM32 peripheral | SPI3, slave, mode 0, direct memory access (DMA) both directions |
| STM32 pins | PA15 negative slave select (NSS), PC10 serial clock (SCK), PC12 master out slave in (MOSI), PC11 master in slave out (MISO) |
| i.MX pads | `UART1_RXD` clock, `UART1_TXD` MOSI, `UART2_RXD` MISO, chip select software-driven on `UART2_TXD_GPIO5_IO25` |

### What each part's datasheet allows on this bus

**Read from both datasheets on 2026-12-01, which until then had not been
done** - every earlier statement about how fast this bus could go was a
measurement or a forum report. The two documents disagree about the ceiling
by nearly a factor of two, and the lower one belongs to the master.

**i.MX 8M Mini**, `IMX8MMIEC` Rev. 2, 11/2022, **Table 30, "ECSPI Master mode
timing parameters"** - the i.MX is the master here, so this is the table that
applies:

| line | parameter | symbol | min | unit |
|---|---|---|---:|---|
| CS1 | ECSPIx_SCLK Cycle Time **- Read** | `tclk` | **43** | ns |
| CS1 | ECSPIx_SCLK Cycle Time - Write | | 15 | ns |
| CS2 | ECSPIx_SCLK High or Low Time - Read | `tSW` | 21.5 | ns |
| CS2 | ECSPIx_SCLK High or Low Time - Write | | 7 | ns |
| CS7 | ECSPIx_MOSI Propagation Delay (CLOAD 20 pF) | `tPDmosi` | -1 to +1 | ns |
| CS8 | **ECSPIx_MISO Setup Time** | `tSmiso` | **18** | ns |

**43 ns is 23.26 MHz**, and it is the READ direction - what the master
samples on MISO. Writing is allowed at 15 ns, which is 66.7 MHz. The
asymmetry is a factor of nearly three and it is in the direction this link
cares about, because every exchange is full duplex. Table 31 covers slave
mode and reverses the two figures, which is the same statement seen from the
other side.

**STM32H747xI/G**, `DS12930` Rev 3, January 2026, **Table 110, "SPI dynamic
characteristics"**, `fSCK` maximum:

| mode | conditions | max |
|---|---|---:|
| Master, SPI1/2/3 | 2.7 < VDD < 3.6 V | 100 MHz |
| Master, SPI1/2/3 | 1.62 < VDD < 3.6 V | 80 MHz |
| Master, SPI4/5/6 | 1.62 < VDD < 3.6 V | 50 MHz |
| Slave **receiver** | 1.62 < VDD < 3.6 V | 100 MHz |
| **Slave transmitter / full duplex** | 2.7 < VDD < 3.6 V | **31 MHz** |
| Slave transmitter / full duplex | 1.62 < VDD < 3.6 V | 29 MHz |

This link is **slave full duplex**, so the figure that applies is **31 MHz** -
not the 100 MHz that slave receiver mode allows. The same table gives
`tv(SO)` data output valid time in slave mode as 12.5 ns typical and 16 ns
maximum at 2.7 to 3.6 V, and `ta(SO)` access time as 9 / 13 / 27 ns.

**So the two ceilings are 23.26 MHz at the master and 31 MHz at the slave,
and the master is the binding one.**

### And composing the two parts puts it lower still

The 43 ns above is what the master needs **given a slave that drives MISO
instantly**. A real slave takes time, and the two delays share one half-period
window - the coprocessor drives MISO on the falling edge, the controller
samples it on the next rising edge:

| term | value |
|---|---|
| `tv(SO)`, coprocessor output valid after the edge | 12.5 ns typ, 16 ns max |
| `tSmiso`, controller input setup before its sample | 18 ns |
| **must fit in half a period** | **30.5 ns typ, 34 ns worst** |

That closes at **16.4 MHz typical, 14.7 MHz worst case**. Against the rates
this controller can produce, which are only 50/n:

| rate | half period | inside 30.5 / 34 ns |
|---|---:|---|
| 10 MHz | 50 ns | yes, ~16 ns spare — **the factory image's setting** |
| 12.5 MHz | 40 ns | yes, ~6 ns spare — the fastest that is |
| 16.67 MHz | 30 ns | no, short by 4 ns worst case |
| 25 MHz | 20 ns | no, short by 10 to 14 ns — **what this link runs at** |
| 50 MHz | 10 ns | no, short by 20 to 24 ns |

Two caveats, both real: the mode-0 edge relationship is taken from the
parameter names rather than from the timing diagrams, which are images in
both documents; and adding two vendors' worst-case figures is pessimistic,
because real parts will not both sit at their limits. The direction is firm -
10 and 12.5 inside, 25 and 50 outside - while the 4 ns by which 16.67 misses
is inside what this method can resolve.

**The controller's hold requirement on this line is zero** - CS9 `tHmiso`,
0 ns - so setup is the only edge-related constraint on the read path and the
only thing a faster clock erodes. `docs/timing.md` carries the full argument,
including what the board measures against the 18 ns specified and why 50 MHz
is a violated sequence rather than a thin margin.

### The clock is a property of the image, not of the board

Two readings, both taken off the hardware, and the heading above used to say
"the clock is 10 MHz, not 20" as though one of them were simply wrong:

```
                                           asked for   produced   overlay
2026-11-24   lmp-factory-image 4.0.3-674-88   10 MHz    10 MHz    no flow-ctrl-gpios
2026-11-29   our own build                    20 MHz  16.67 MHz   flow-ctrl-gpios present
```

**The two columns are not the same thing**, and on 2026-11-29 they were
confused: the property was read as 20 MHz and used as a rate in a day's worth
of arithmetic. The module clock is 50 MHz, the controller divides it, so only
50/n is produced - 50, 25, 16.67, 12.5, 10 - and a request for 20 is served
with 16.67. The factory image asked for 10 and got exactly 10 because 50/5
lands on it.

Read on 2026-11-29 as a four-byte big-endian cell from
`/proc/device-tree/soc@0/bus@30800000/spba-bus@30800000/spi@30840000/x8h7@0/spi-max-frequency`:
`01312d00`, which is 20,000,000. **So our image does run the vendor overlay
and does clock the link at 20 MHz**, which is exactly what the 2026-11-24
entry predicted for an image built with the current overlay.

The instruction that entry ended with stands and is why this heading changed:
**record the clock beside any throughput number**, because otherwise a later
reading cannot tell a faster link from a changed design. The first draft of
2026-11-29's cadence measurement used 20 MHz from the vendor's repository
without reading it, which happened to be right for that image and was still
an assumption.

This file previously recorded 20 MHz from the device tree with the Linux
driver requesting 25 MHz. Both came from reading the vendor's repository
rather than this board. Checked properly on 2026-11-24, they turn out to be
one real disagreement and one claim with no source at all.

**20 MHz is real, and it is the same property on the same node.** It is in the
vendor's Yocto layer:

```
meta-partner-arduino, main branch
recipes-bsp/device-tree/lmp-device-tree/portenta-x8/ov_som_x8h7.dts

  x8h7: x8h7@0 {
      compatible = "portenta,x8h7";
      flow-ctrl-gpios = <&gpio1 14 GPIO_ACTIVE_LOW>;
      spi-max-frequency = <20000000>;
```

**25 MHz has no source.** The driver holds no clock literal of any kind. It
reads the property and uses it:

```
of_property_read_u32(spi->dev.of_node, "spi-max-frequency", &value)
spidev->speed_hz = value;
```

So the driver cannot ask for more than the device tree gives it, and the
"requests 25 MHz" line was an invention. It is removed rather than corrected.

**And this board is not running that overlay.** The disagreement is not a
mystery about one number - the node is a different shape. The overlay above
declares `flow-ctrl-gpios`; a search of this board's entire live device tree
finds no `flow-ctrl` property anywhere, and the live node carries
`interrupts`/`interrupt-parent` instead. Image is `lmp-factory-image`
4.0.3-674-88.

Read from the running system:

```
/proc/device-tree/soc@0/bus@30800000/spi@30840000/x8h7@0/spi-max-frequency
  00989680   = 10,000,000
```

Four bytes, one big-endian cell, exactly 10 MHz. Whatever a repository says
about some configuration, the image on this unit is clocked at half of it.

So on **that** image the raw ceiling is about **1.25 MB/s**, not 2.5.
`MEASURED.md` carries the revised arithmetic and what it does to the capacity
figures — two conclusions survive it and one does not.

**So the clock is a property of the image, not of the board** — and that is a
design constraint rather than trivia. An image carrying the vendor's current
overlay would clock this same silicon at 20 MHz and **double** every capacity
figure. Anything tuned to 10 MHz is tuned to that image version.

**Confirmed on 2026-11-29: ours is such an image** - it carries the overlay,
`flow-ctrl-gpios` and all. But it does not double anything: the overlay asks
for 20 MHz and the divider delivers **16.67**, so the ceiling for the image
this project builds is **2.08 MB/s** against the factory image's 1.25, a
factor of five thirds rather than two.

What follows for the reduction boundary: do not fit it to 10 MHz. Size it so
the boundary can move, which is what the frame format was chosen for in the
first place, and record the clock alongside any throughput number so a later
reading can tell a faster link from a changed design.

**The general form, and this file is named for it.** Everything here is read
rather than observed, so a figure taken from a repository describes whatever
configuration that repository was built for — possibly a newer one than the
image in front of you. When one of these numbers can be read off the board
instead, read it off the board, and say which image it was read from.

All four STM32 pins exist on the AI package and are named in Zephyr's
pin-control file for it, so the link needs no pin-control work of our own:
`spi3_nss_pa15`, `spi3_sck_pc10`, `spi3_miso_pc11`, `spi3_mosi_pc12`. Checked
2026-11-23 against `stm32h747a(g-i)ix-pinctrl.dtsi`.

Source: `arduino/portentax8-stm32h7-fw` `doc/PROTOCOL.md` and `src/spi.c`;
`arduino/meta-partner-arduino`
`recipes-bsp/device-tree/lmp-device-tree/portenta-x8/ov_som_x8h7.dts`.

## Control and debug lines between the chips

| i.MX line | Function |
|---|---|
| `GPIO1_IO8` | STM32 SWDIO |
| `GPIO1_IO15` | STM32 SWCLK |
| `GPIO1_IO10` | STM32 NRST |
| `GPIO1_IO11` | STM32 BOOT0, pulled down, not driven by the stock OpenOCD configuration |
| `GPIO1_IO9` | STM32 interrupt to the host — **edge-triggered (falling)**, from `/proc/interrupts`; the device tree says level and is overridden |
| `GPIO1_IO14` | flow control, role not explained in the vendor source |

### The STM32 side of those lines, from the official pinout

Added 2026-11-29 from `ABX00049-full-pinout.pdf` page 5, which carries the
mapping the vendor source only gives as comments. The page's labels are vector
outlines rather than text, so it has to be rendered to be read.

| STM32H747AII6 | i.MX8M Mini | what uses it |
|---|---|---|
| `PA_13` | `GPIO 8` | serial wire debug data |
| `PA_14` | `GPIO 15` | serial wire debug clock |
| `RESET` | `GPIO 10` | reset |
| `BOOT0` | `GPIO 11` | boot mode |
| `PA_0` | `GPIO 7` | marked **SPARE**; the vendor device tree comments it as the M4's red light |
| `PC_1` | `GPIO 9` | marked **SPARE**; the bridge uses it as its interrupt |
| `PE_5` | `GPIO 14` | marked **SPARE**; the bridge uses it as flow control |

**Arduino marks three of these "SPARE (free for user code)" and the bridge
protocol uses two of them anyway.** That matters for firmware written here
rather than forked: a replacement Cortex-M7 image has to drive `PC_1` as the
transfer request and `PE_5` as flow control, or the host never learns there is
anything to collect, and nothing in the pinout says so.

**The page is a summary and not a complete list.** Its
microcontroller-to-microcontroller block shows these seven lines and omits the
serial peripheral interface link entirely — the link the whole bridge runs on,
which is recorded above under "The inter-chip link" from the schematic and the
vendor protocol document. So absence from that page is not evidence that a
connection does not exist; it is evidence about the page.

**And the link's pads are named after serial ports, which is worth knowing
before anyone goes looking for one.** From the table above: the clock is on
`UART1_RXD`, the master output on `UART1_TXD`, the master input on
`UART2_RXD`, and the chip select on `UART2_TXD_GPIO5_IO25`. These are i.MX8M
Mini pad names with `ECSPI3` mux options, so on a schematic the nets between
the two microcontrollers carry UART labels while carrying a serial peripheral
interface. Reading those labels as a serial port between the chips is the
natural mistake and it is wrong by one layer: the port is the pad's name, not
its function here.

### Is there a serial port between the two chips? Not one Linux uses

Asked 2026-11-29. There is a `ttyX0`, and it is **not a wire**:

```
x8h7uart: ttyX0 at I/O 0x0 (irq = 0, base_baud = 1500000) is a unknown
/sys/class/tty/ttyX0/device -> ../../../x8h7uart
```

Address zero and interrupt zero, on a platform device the bridge driver
creates. It is a serial port tunnelled through the link as subframes.

The device tree carries exactly one device facing the coprocessor, and it is
on the serial peripheral interface:

```
x8h7 node: /soc@0/bus@30800000/spba-bus@30800000/spi@30840000/x8h7@0
on bus:    spi@30840000     compatible: fsl,imx8mm-ecspi
```

All four of the i.MX's own serial ports are enabled, and only the console is
open:

```
serial@30860000 okay    serial@30880000 okay    serial@30890000 okay    serial@30a60000 okay
ttymxc0 0 opener(s)   ttymxc1 0   ttymxc2 3   ttymxc3 0
```

Per the pinout, one goes to the wireless module and one to the J1 connector.
**What this establishes is that nothing Linux uses ties a serial port to the
coprocessor** — it does not rule out an unused trace, which would need the
schematic rather than the pinout.

A trap worth repeating, because this repository already recorded it and it was
walked into again: **`find /proc/device-tree` returns nothing**, because that
path is a symbolic link and `find` treats one as a leaf. The queries above use
`/sys/firmware/devicetree/base`.

**Linux reflashes the STM32 by bit-banging serial wire debug (SWD) over these
general-purpose input/output (GPIO) lines**, using OpenOCD running on the i.MX
with the `imx_gpio` adapter driver. No external probe and no cable are
involved. SWD does not depend on the Cortex-M7 executing, which is what makes a
bad M7 image recoverable rather than a bench visit.

One caution carried from the vendor configuration: its timing coefficients
carry a comment saying they were calibrated for a different i.MX part at a
different clock. They evidently work, but they are not tuned for this chip.

Source: `arduino/portentax8-stm32h7-fw` `openocd/openocd_script-imx_gpio.cfg`,
`scripts/program.sh`, `scripts/program-h7.sh`, and the device-tree excerpt in
`doc/PROTOCOL.md`.

## Wire format

Each exchange is two SPI transfers. First a 4-byte header, then one full-duplex
payload exchange whose length is the larger of the two sides' queued lengths.

```
header    size   u16   total superframe length, maximum 2048 bytes
          check  u16   the length XOR 0x5555

superframe = zero or more subframes, concatenated
subframe   peripheral u8
           opcode     u8
           size       u16
           data       size bytes
```

There is no payload cyclic redundancy check (CRC), no acknowledgment and no
retry. The only integrity field is the 2-byte header check.

**The Linux driver truncates at 1024 bytes**, so although the documented
superframe limit is 2048, the practical per-subframe ceiling is 1024.

Source: `arduino/portentax8-stm32h7-fw` `doc/PROTOCOL.md`;
`arduino/meta-partner-arduino` `recipes-kernel/kernel-modules/x8h7/x8h7_drv.c`
(`X8H7_PKT_SIZE`).

## Peripheral identifiers

The Linux hook table has 16 entries; the STM32 dispatcher allows 20. A subframe
whose identifier has no registered Linux hook is dropped silently.

| Identifier | Owner |
|---|---|
| `0x01` | analog-to-digital converter (ADC), exposed as industrial input/output (IIO) |
| `0x02` | pulse-width modulation (PWM) |
| `0x03`, `0x04` | controller area network (CAN) controllers 1 and 2 |
| `0x05` | universal asynchronous receiver/transmitter (UART), a tty device |
| `0x06` | real-time clock (RTC) |
| `0x07` | general-purpose input/output |
| `0x09` | STM32 firmware version and unique identifier, `/dev/x8h7_h7` |
| `0x0A` | generic byte pipe, `/dev/x8h7_ui` |

Free below 16: `0x08` and `0x0B` through `0x0F`.

**`0x0A` is the one this project rides.** Its Linux module is a plain character
device: a write becomes one subframe with opcode `0x01`, a read blocks until
data arrives. Up to 1024 bytes per write; a packet that would overflow the
buffer is dropped. In stock firmware the STM32's M7 forwards this channel to
its M4 over remote processor messaging (RPMsg).

Source: `recipes-kernel/kernel-modules/x8h7/` — `x8h7.h`, `x8h7_drv.c`,
`x8h7_ui.c`, `x8h7_h7.c`, `x8h7_adc.c`, `x8h7_uart.c`.

## Flashing paths

| Target | Mechanism |
|---|---|
| STM32 Cortex-M7 | OpenOCD over bit-banged SWD from Linux, image at `0x08000000` |
| STM32 Cortex-M4 | flash bank 2 at `0x08100000`, 1 MB; the M7 checks the first word and starts the core |

The Cortex-M4 address is confirmed independently by the vendor's own build
configuration for this board, which is useful because it is a different source
from the device header:

```
portenta_x8.build.extra_ldflags = -DCM4_BINARY_START=0x08100000 \
                                  -DCM4_BINARY_END=0x08200000
portenta_x8.build.mcu           = cortex-m4
portenta_x8.build.fpu           = -mfpu=fpv4-sp-d16
portenta_x8.upload.tool         = adb
```

So the Cortex-M4 owns a 1 MB window at `0x08100000`, has a single-precision
floating-point unit, and the vendor's upload path runs over the Android Debug
Bridge. This matches the `flash1` node Zephyr already declares for this part,
so no partition work of our own is needed.

## Carrier switches, and what they must be for this board

From the carrier's datasheet, revision dated 19/11/2026. Three switches, and
two of them have a required position for **this** board specifically rather
than for the carrier's other supported modules.

| Switch | Name | Required here |
|---|---|---|
| `SW1` | boot select | **all positions OFF** — normal operation. All positions ON selects boot mode |
| `SW2` | controller area network (CAN) enable | either; it gates the onboard CAN transceiver to the screw terminal. OFF when CAN is unused |
| `SW3` | Ethernet center tap | **all positions OFF** — this is what *enables* Ethernet on this board |

Quoted exactly, because the polarity is easy to get backwards:

> ETH CENTER TAP (SW3): All positions OFF to enable Ethernet for the Portenta
> X8 board; for the Portenta C33 and H7 boards, Ethernet is always enabled
> regardless of the switch positions
>
> BOOT SEL: All positions ON to enable BOOT mode, all positions OFF to enable
> NORMAL operation mode

Two things worth drawing out:

**`SW3` is the only switch that decides whether this board has Ethernet at
all.** The other two modules the carrier supports have Ethernet unconditionally,
so a carrier set up for one of those, or left in a default, can leave this
board with no network — and nothing about that failure points at a switch.

**`SW1` is all-or-nothing.** The datasheet describes only "all ON" and "all
OFF". A mixed setting is not documented, so it is not a described state.

### No switch controls the universal serial bus role

Checked deliberately, because a carrier forcing the port to host would explain
a board that boots and never appears to a host. **The datasheet documents no
such switch, jumper or selector.** What it does say:

- `J13` is a USB-A 2.0 **female** connector — a host port on the carrier, "for
  data logging operations".
- The module's **own** USB-C connector is the one that carries video, and is
  also a way to power the carrier: "Carrier powered through the USB-C port of
  the connected Portenta family board to the carrier."

So the two are separate connectors rather than one controller being switched
between roles, and there is no documented setting that would stop the module's
own connector acting as a device.

**Not stated anywhere in the datasheet:** how many positions each switch has
(the text only ever says "all positions"), the factory default of any switch,
and anything at all about the Android Debug Bridge on this carrier.

## The debug connector

`J3`, a male JTAG connector, wired through to the high-density connector:

| `J3` pin | Signal | High-density pin |
|---|---|---|
| 2 | `JTAG_SWD` | J1-75 |
| 4 | `JTAG_SCK` | J1-77 |
| 6 | `JTAG_SWO` | J1-79 |
| 8 | `JTAG_TDI` | J1-78 |
| 9 | `JTAG_TRST` | J1-80 |
| 10 | `JTAG_RST` | J1-73 |

**CORRECTED 2026-11-30, and the correction runs the opposite way.** This file
said the high-density pins carry the STM32's debug port and that `J3` was
therefore not a route into Linux. **It reaches the application processor.**
Measured with an external probe on the carrier's header: the probe's own device
script for this part ran, and the identity codes came back from the
application processor's core rather than the coprocessor's.

```
  J-Link script: iMX8M Mini Cortex-M4 J-Link script
  Found SW-DP with ID 0x5BA02477
  [1]Comp[0] @ 0x80410000: Cortex-A53
  [1]Comp[1] @ 0x80420000: CTI-A53
  Debug architecture: ARMv8
```

The wrong claim had been derived from the pin *names* in a pinout rather than
from anything that answered, which is how it survived: a label contradicts
nothing.
Asking the silicon and reading the identity codes back is what settled it.

**What the header can and cannot do**, since both halves matter:

- It **cannot halt** the core. The core reports external debug access disabled,
  the pinned probe software will not drive a 64-bit core over the two-wire
  interface, and the four-wire interface finds no chain here because a ten-pin
  debug cable leaves the data-in pin unconnected.
- It **can read** registers and memory with no Linux running, because the debug
  access port needs no core control. That is the only read path into this board
  when the network is down and no console is wired, and it is what
  `tools/imxpeek.py` uses.

The coprocessor's own debug port is **not** on this header. It is reached only
over the application processor's `GPIO`, which is why the vendor bit-bangs
`SWD` from Linux - and why a coprocessor fault that stops Linux booting is
recoverable from neither direction. See `docs/RECOVERY.md`.

### The board's USB identity

The board enumerates as **`2341:0061`**, and that is its only identity in the
vendor's board definition. Worth writing down because the Arduino development
environment's port list is not filtered by the selected board, so a port
belonging to something else can be selected for this board without complaint —
and an upload then goes to the wrong chip.

Nearby identities on this bench that are **not** this board: `2341:1002` is an
UNO R4 WiFi presenting its debug-probe interface, and `2FE3:0004` is a Zephyr
composite device, which several boards here enumerate as.

Source: `mbed_portenta` `boards.txt` and `renesas_uno` `boards.txt`.

The vendor's update script compares a version string read from a sysfs entry
against a string found at a fixed offset inside the candidate image, and
reflashes only on a difference.

The vendor's documentation names a different directory for a manual image copy
than the path its flashing script reads, which looks like a trap. **It is not,
on this image:** the script's path is a symbolic link into the documented one,
so both reach the same file and the documented procedure works. Confirmed on
hardware — see `MEASURED.md`, 2026-11-24.

Source: `arduino/portentax8-stm32h7-fw` `README.md`, `scripts/program.sh`,
`scripts/program-h7.sh`, `src/m4_util.c`.

## The i.MX Cortex-M4: absent from the vendor layer, not proven unavailable

There is **no** remote-processor node, no mailbox node and no reserved-memory
carve-out in Arduino's board device-tree sources, and the board's kernel
configuration fragment is seven lines containing nothing about remote
processors or RPMsg.

That establishes "absent from Arduino's layer". It does **not** establish
"unavailable on the shipped image", because the NXP base device-tree include
and the upstream default configuration were not read. The distinction matters
and the question is settled on the running board, not here.

Source: `arduino/meta-partner-arduino`
`recipes-bsp/device-tree/lmp-device-tree/portenta-x8/arduino_portenta-x8.dts`,
`recipes-bsp/device-tree/lmp-device-tree/portenta-mx8mm/arduino_portenta-mx8mm.dtsi`,
`recipes-kernel/linux/linux-lmp-fslc-imx/portenta-x8/portenta-x8.cfg`.

## Zephyr board support: does not exist for this board

Checked 2026-11-23. **There is no Zephyr board definition for the Portenta
X8**, from any source.

- Upstream Zephyr has `arduino_portenta_h7/stm32h747xx/m4` and `.../m7`. Those
  are the Portenta H7 — the 168-pin XI package on a different carrier.
- Arduino's own Zephyr core covers the Giga R1, the Nano family, the Nicla
  family, Opta, the Portenta C33 and the Portenta H7. **The X8 is not in it.**
  Its board list was read out of the package index, not inferred.
- Arduino's supported path for the X8's Cortex-M4 is Mbed, through the
  `arduino:mbed_portenta:portenta_x8` board.

This is a gap to fill rather than a wall, because **it is the same
STM32H747 silicon** — only the package differs. A board definition derived
from the Portenta H7's, with the 112-pin AI package pin control and this
board's flash layout, is the work.

**The vendor's Cortex-M4 flashing service consumes an ELF file**, which is
exactly what a Zephyr build produces. The delivery path already accepts the
artifact type.

### The Cortex-M4 launch check, and why a stock Zephyr image fails it

The Cortex-M7 decides whether to start the Cortex-M4 with one test, and there
is no comment in the vendor source explaining it:

```c
int m4_app_valid = (((*(__IO uint32_t *) FLASH_BANK2_BASE) & 0xFF000000) == 0x10000000);
```

That is the only validity check on the Cortex-M4 image. No length, no checksum,
no other magic value.

The first word of an Arm vector table is the initial stack pointer, so the test
says: *this image's stack must live somewhere in `0x10xxxxxx`*. From the
manufacturer's own device header:

```c
#define D2_AXISRAM_BASE   (0x10000000UL) /* up to 288KB, accessible over AXI */
#define FLASH_BANK2_BASE  (0x08100000UL)
```

So `0x10000000` is the **AXI alias of the D2 domain static random access
memory (SRAM)**.

**The trap:** Zephyr's STM32H747 Cortex-M4 device tree places `sram1` at
`0x30000000`, which is the **AHB alias of that same physical memory**. Same
RAM, different address. A stock Zephyr Cortex-M4 image therefore begins with
`0x30xxxxxx`, fails the top-byte test, and **the Cortex-M7 silently never
starts it** — no error, no log, nothing to debug against.

**The cure is one device-tree node** in this board's definition: declare the
memory at its AXI alias and choose it, rather than inheriting the AHB one.

```dts
/ {
	soc {
		sram_d2_axi: memory@10000000 {
			compatible = "mmio-sram";
			reg = <0x10000000 DT_SIZE_K(288)>;
		};
	};

	chosen {
		zephyr,sram = &sram_d2_axi;
	};
};
```

This is not a workaround for a vendor bug. The check is a cheap test for *was
this image linked the way our toolchain links one*, and matching it costs
nothing because the memory is identical either way.

**Not yet verified on hardware.** The addresses and the check are read from
the manufacturer's header and the vendor's source. That a Zephyr image built
this way actually boots is a claim for `MEASURED.md`.

Source: Zephyr board documentation and device-tree sources; the Arduino package
index, read locally; `arduino/portentax8-stm32h7-fw` `src/m4_util.c`;
STMicroelectronics `stm32h747xx.h`.

## Licensing of the firmware being forked

Arduino's STM32H747 bridge firmware is GPL-3.0-or-later, stated on its
repository page and in the header of every source file read. Its dependencies —
the STMicroelectronics hardware abstraction layer, CMSIS, and OpenAMP — are
permissive and compatible with it.

Source: `arduino/portentax8-stm32h7-fw` repository page and source headers.
