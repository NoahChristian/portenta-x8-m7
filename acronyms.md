# Terms used in this repository

**Abbreviations are expanded on first use in each file and then used in short
form.** The file is the unit, not the repository, because a reader opens one
file. This list is the place a term can be looked up when that fails, and it is
also what `tools/acrocheck.py` reads:

```
python tools/acrocheck.py                     every tracked .md
python tools/acrocheck.py --list              undefined terms, with counts
python tools/acrocheck.py --first-use README.md
python tools/acrocheck.py --selftest          both directions
```

The default check asks only *is this term defined anywhere a reader can reach*,
which is a fact about this file rather than a judgment about prose. Whether a
document expands a term at its own first use is the stricter `--first-use`
question, and it is asked of `README.md` only — not of dated captures under
`docs/`, where the convention is to leave a measured result as it was written.

## The gate, and installing it in a fresh clone

`--staged` runs from this repository's `.git/hooks/pre-commit`, after the
secrets and spelling gates. **A hook is per-clone and is not tracked**, so a
fresh clone has the checker and no gate. The global `installhooks.py` wires
only the secrets and one-line-message gates, so this one is added by hand.

Add these lines to `.git/hooks/pre-commit` with an editor — not by piping them
through a shell, which mangles backslashed paths on this bench:

```sh
if [ ! -f "tools/acrocheck.py" ]; then
  echo "pre-commit: checker missing, refusing the commit:" >&2
  echo "  tools/acrocheck.py" >&2
  exit 1
fi
python tools/acrocheck.py --staged || exit 1
```

They go **above every `exit 0` and every `exec`** in that file, or they land
below one and never run. A missing `tools/acrocheck.py` refuses the commit
rather than skipping; so does a missing `acronyms.md` — *nothing was checked*
is not a pass. Then prove it fires rather than reading it: plant an undefined
term in a staged document, watch the commit be refused by name, remove it. A
control that has never been seen to fire has not been tested.

Identifiers as they appear in code are not in scope and never will be:
`X8H7_PKT_SIZE` is a name, not a word. Neither are part and register numbers —
`ADS131M04`, `STM32H747`, `GPIO1_IO9` — which the checker exempts by pattern.

## Part, package and vendor designators

These are names rather than abbreviations, and they are listed because a reader
still has to be able to look them up — not because they expand into anything
useful. They are cured here rather than by editing `tools/acrocheck.py`,
because that checker now exists in more than one repository on this bench and
the copies have to stay byte-identical. The glossary is the per-repository
customization point; the checker is not.

| Term | What it is |
|---|---|
| `AI` | STM32H747 package suffix — 112 pins. The one on this board |
| `CMSIS` | Cortex Microcontroller Software Interface Standard |
| `DRAM` | dynamic random-access memory — the board's 2 GiB of LPDDR4, which a reset does not preserve |
| `GNU` | GNU's Not Unix — the recursive name of the project behind the GPL |
| `MX` | as in `i.MX`, NXP's applications-processor family |
| `NXP` | the semiconductor manufacturer; the name is not an abbreviation of anything current |
| `ETH` | Ethernet, as abbreviated on a carrier's silkscreen |
| `CENTER` | not an abbreviation — part of a switch's silkscreen label (`ETH CENTER TAP`) |
| `NORMAL` | not an abbreviation — a word capitalized inside a quoted datasheet switch table |
| `TAP` | not an abbreviation here — part of the same silkscreen label, meaning the transformer center tap |
| `SEL` | select, as abbreviated on a carrier's silkscreen (`BOOT SEL`) |
| `UNO` | not an abbreviation — part of a board family name, and capitalized by its maker |
| `USB-A` | the rectangular host-side universal serial bus connector |
| `USB-C` | the reversible universal serial bus connector |
| `XI` | STM32H747 package suffix — 168 pins. **Not** the one on this board |

## Processors, cores and buses

| Term | Expansion |
|---|---|
| `ABI` | application binary interface — the layout and calling rules compiled code agrees on |
| `AHB` | advanced high-performance bus |
| `AP` | application processor — here, the i.MX 8M Mini side |
| `AXI` | advanced extensible interface |
| `ASCII` | American Standard Code for Information Interchange — the character set the transport's status package is written in |
| `CAN` | controller area network |
| `SDO` | service data object — the CANopen request and reply for reading or writing one entry of a node's object dictionary |
| `CS` | chip select |
| `CPUID` | the Cortex-M identification register at `0xE000ED00`: implementer, variant, part number and revision |
| `CPU` | central processing unit — here, time a thread spent executing on one, as `/proc/<pid>/schedstat` counts it |
| `ADB` | Android Debug Bridge — the vendor's documented route to the board over universal serial bus; the daemon is absent from the image this board currently runs |
| `DHCP` | dynamic host configuration protocol — how both of this board's interfaces are given an address, and why neither address is a stable handle |
| `DMA` | direct memory access |
| `DNS` | domain name system. Multicast DNS is the variant with no server, where a host answers for its own name on the local link; it is what makes `portenta-x8.local` resolve |
| `PIO` | programmed input/output — the processor moving each byte itself, the alternative to DMA |
| `MMIO` | memory-mapped input/output — a peripheral register reached as an address, so a read of one costs a bus transaction rather than a register move |
| `SDMA` | smart direct memory access — the i.MX DMA engine, a coprocessor running a per-peripheral script |
| `wml` | water mark level — the controller's DMA burst threshold, `MX51_ECSPI_DMA_RX_WML` in the register and `spi_imx->wml` in its driver. Lowercase because it is that driver's own identifier, which is also why `acrocheck.py` cannot see it: the checker looks for capitalized terms |
| `ECSPI` | enhanced configurable serial peripheral interface — the i.MX controller driving the inter-chip link |
| `FIFO` | first in, first out — the controller's transmit and receive queues, 64 words deep on the ECSPI |
| `SMC` | start mode control — the ECSPI bit choosing whether a burst starts when the FIFO is written or only on `XCH` |
| `SS` | slave select — the i.MX reference manual's name for chip select |
| `XCH` | exchange — the ECSPI bit that starts a burst when `SMC` is clear |
| `EXTI` | extended interrupts and events controller — the coprocessor's edge detector, which is what turns a chip-select edge into an interrupt. Its registers are shared between this part's two cores, so the driver serializes every access to them with a hardware semaphore |
| `HSEM` | hardware semaphore — the block at 0x58026400 that arbitrates between the coprocessor's two cores; the EXTI driver takes and releases one per interrupt line it examines |
| `RCC` | reset and clock control — the coprocessor block holding the oscillator enables, the loop multipliers and dividers, and the bus prescalers. Shared between this part's two cores, so every write to it is guarded by a hardware semaphore |
| `PLL` | phase-locked loop: a frequency multiplier a clock is derived from. The STM32 has three, and only the first drives its core; the i.MX's system PLLs feed its own Cortex-M4 |
| `SYSCLK` | system clock — the loop output after its own divider, before the bus prescalers. On this board it equals the core clock, because the core prescaler is one |
| `HCLK` | the bus clock, `SYSCLK` divided by the bus prescaler. It is the frequency the flash wait states are chosen against, which is why it and `SYSCLK` must not be confused |
| `DIVP` | the first loop's output divider, the field that sets `SYSCLK` from the loop frequency. It is what `m7/boards/coreclock.overlay` varies to make the nine core-clock rungs |
| `DIVM` | the first loop's input divider, which divides the 64 MHz `HSI` down to the loop's reference. It is 8 on this board, so the reference is 8 MHz, and nothing at runtime changes it |
| `DIVN` | the first loop's multiplier, which sets the loop frequency as the reference times `DIVN`. With an 8 MHz reference the loop's 192 to 960 MHz band allows 24 to 120. It shares `RCC_PLL1DIVR` with `DIVP`, so it can only be written while the loop is stopped |
| `HSI` | high-speed internal oscillator — the coprocessor's own 64 MHz source. It feeds the loop on this board, and is what the system clock parks on while the loop is reconfigured |
| `VOS` | voltage scale — the core regulator's setting, 0 to 3, where 0 is the overdrive scale and the highest voltage and 3 the lowest. Each scale caps `SYSCLK` and `HCLK`. On this part scale 0 is the scale 1 field value plus the `ODEN` bit in `SYSCFG_PWRCR` |
| `UDC` | USB device controller — the side that answers a host rather than enumerating one |
| `OTG` | on-the-go — a USB port able to take either role, selected at run time |
| `FPU` | floating-point unit |
| `GPIO` | general-purpose input/output |
| `IRQ` | interrupt request — the line a device raises to ask for attention |
| `XOR` | exclusive or — the bitwise operation this protocol's only check field uses |
| `GB` | gigabyte |
| `WSL` | Windows Subsystem for Linux — the Linux environment the image is built in |
| `CONREG` | control register — the ECSPI control register, which holds the clock dividers |
| `HSEM` | hardware semaphore |
| `ISR` | interrupt service routine |
| `I2C` | inter-integrated circuit bus |
| `MCU` | microcontroller unit |
| `MPU` | memory protection unit (also refers to microprocessor unit) — the Cortex-M7's unit that sets access and cache attributes per address region; Zephyr's non-cacheable section is one such region |
| `MPU` | microprocessor unit (also refers to memory protection unit) — a processor that runs an operating system from external memory, as the i.MX 8M Mini does here |
| `OCRAM` | on-chip random-access memory |
| `PWM` | pulse-width modulation |
| `RAM` | random-access memory |
| `RDC` | resource domain controller: the i.MX block that assigns each core, peripheral and memory region to an access domain |
| `MU` | messaging unit: the i.MX's doorbell and mailbox registers between its Cortex-A53 cores and its Cortex-M4 |
| `SPDIF` | Sony/Philips digital interface, a serial digital audio format |
| `MIPI` | Mobile Industry Processor Interface, the alliance whose camera and display serial interfaces the i.MX carries |
| `ROM` | read-only memory |
| `RTC` | real-time clock |
| `RTOS` | real-time operating system |
| `CSTART` | serial-peripheral register bit that releases a transfer. In peripheral mode it is a gate rather than a trigger: until it is set the peripheral ignores the clock entirely, which is what makes it possible to fill the transmit queue with no clock able to steal from it |
| `CTSIZE` | the count of frames STILL OUTSTANDING in the current transfer, in the serial peripheral's status register. `CTSIZE` equal to `TSIZE` means armed and never clocked; between zero and `TSIZE` means a transfer stopped part way |
| `EOT` | end of transfer — the serial peripheral's statement that it has moved every frame it was armed for. It drives this project's exchange cycle, because unlike a slave-select edge it cannot occur part way through a transfer |
| `IER` | interrupt enable register |
| `SDIO` | secure digital input/output |
| `SoC` | system on chip |
| `SMU` | source-measure unit: a supply that measures what it delivers |
| `SPE` | serial peripheral enable, the bit that powers the peripheral up. Set before anything is loaded, because the transmit register will not accept a byte until it is |
| `SPI` | serial peripheral interface |
| `SR` | status register |
| `SRAM` | static random-access memory |
| `SSH` | Secure Shell — the network login every board-side tool here runs over. The board's `sshd.socket` accepts 64 connections at once and drops the rest |
| `ST` | STMicroelectronics, who make the coprocessor on this module. The authority for anything about that part's registers: they publish the reference manual and a permissively licensed driver, so a register-level question goes to them first. See docs/PROVENANCE.md |
| `TCM` | tightly coupled memory |
| `DTCM` | data tightly coupled memory — the core's own data memory, reached without the cache. Zephyr writes zero over all of it at every reset to initialize its error-correcting code, so nothing kept there survives a restart |
| `TSIZE` | the number of frames a transfer is armed for, in the serial peripheral's second control register. Both ends of this board's link must set the same value at every instant: the coprocessor arms exactly this many and the application processor clocks exactly this many, so a disagreement moves bytes that mean nothing in both directions. **The value is negotiated at runtime, not paired at build time** — either end can command a new length, and both fall back to 256 when they stop seeing valid exchanges. Because this peripheral uses software slave-select management it is a clock counter rather than a framer, so a mismatched length does not necessarily break framing: it can concatenate several of the controller's transfers into one exchange and still present a plausible header, which is why the check field rather than the header is what detects a disagreement |
| `TLS` | transport layer security — it provides confidentiality, which is a different property from the signature that decides whether an image may run |
| `ULPI` | UTMI+ low pin interface — the universal serial bus transceiver interface |
| `UART` | universal asynchronous receiver/transmitter |
| `USART` | universal synchronous/asynchronous receiver/transmitter — ST's serial peripheral; USART2 is the host's `/dev/ttyX0` |
| `LSE` | low-speed external oscillator — the 32.768 kHz crystal the real-time clock runs from |
| `DBP` | disable backup domain protection - the bit in this chip's power control register that makes the clock and its backup registers writable. Set means writable, which reads backwards |
| `ESRCH` | the POSIX error code for "no such process", which a shell reports as that phrase. A suspend that unwinds with it is not talking about a process; see docs/MEASURED.md |
| `WFI` | wait for interrupt - the Arm instruction that puts a core to sleep until one arrives. Halting a core asleep in one reports the program counter of the instruction AFTER it |

## The inter-chip link

| Term | Expansion |
|---|---|
| `CCITT-FALSE` | the name of one CRC-16 variant — International Telegraph and Telephone Consultative Committee polynomial, with the non-reflected initial value that the "FALSE" distinguishes |
| `CRC` | cyclic redundancy check |
| `S` | as in format S: the stock code from Arduino's message format, what the vendor's host driver sends. 8-bit words, no check field. See `docs/JOURNAL.md`, 2026-12-10 |
| `P` | as in format P: the custom project code from this repository, what this project's host driver sends. 32-bit words with a CRC over the block. See `docs/JOURNAL.md`, 2026-12-10 |
| `DRDY` | data ready — the converter's conversion-complete output |
| `MISO` | master in, slave out |
| `MOSI` | master out, slave in |
| `KB` | kilobyte |
| `MB` | megabyte |
| `NRST` | negative reset — the STM32's active-low reset input |
| `NSS` | negative slave select |
| `SWCLK` | serial wire debug clock |
| `SWDIO` | serial wire debug data input/output |
| `TBD` | to be determined |
| `OpenAMP` | open asymmetric multiprocessing — the framework carrying RPMsg |
| `RPC` | remote procedure call |
| `RPMsg` | remote processor messaging |
| `SCK` | serial clock |
| `SCLK` | serial clock, as the i.MX datasheet spells it |
| `VDD` | the supply voltage a datasheet figure is conditioned on |
| `CLOAD` | the capacitive load a datasheet timing figure assumes |

## Measurement and signal processing

| Term | Expansion |
|---|---|
| `ADC` | analog-to-digital converter |
| `DFT` | discrete Fourier transform |
| `DSP` | digital signal processing |
| `FFT` | fast Fourier transform |
| `IIR` | infinite impulse response |
| `OSR` | oversampling ratio |
| `RMS` | root mean square |
| `SPS` | samples per second |

## Debug, flashing and updates

| Term | Expansion |
|---|---|
| `DFU` | device firmware upgrade |
| `DT` | device tree |
| `ELF` | executable and linkable format |
| `ERROR` | not an abbreviation — a word the x8h7 driver prints capitalized in its header dump, kept verbatim so a captured measurement does not have to be edited to satisfy a checker |
| `FLASH` | not an abbreviation — the linker's name for the flash memory region, and it appears capitalized in captured build output. Listed so that a verbatim capture does not have to be edited to satisfy a checker |
| `IIO` | industrial input/output — the Linux subsystem |
| `JTAG` | joint test action group — the debug and boundary-scan interface |
| `NVRAM` | non-volatile random-access memory — on a radio module, the per-board calibration data the driver loads beside the firmware |
| `NVS` | non-volatile storage |
| `OTA` | over the air |
| `SWD` | serial wire debug |

## Cryptography and licensing

| Term | Expansion |
|---|---|
| `DER` | distinguished encoding rules |
| `ECDSA` | elliptic curve digital signature algorithm |
| `GPL` | GNU General Public License |
| `HMAC` | hash-based message authentication code |
| `LGPL` | GNU Lesser General Public License |
| `MIT` | Massachusetts Institute of Technology License |
| `PEM` | privacy-enhanced mail — the base64 key container format |
| `SEC1` | Standards for Efficient Cryptography 1 — the document that defines the uncompressed public key point encoding this project's signed images verify against |
| `SHA` | secure hash algorithm |

## Host side and networking

| Term | Expansion |
|---|---|
| `AAAA` | the name-system record type carrying an IPv6 address, four times the width of the original `A` record and named for it |
| `ACM` | abstract control model |
| `API` | application programming interface |
| `CDC` | communications device class |
| `HTML` | hypertext markup language |
| `HTTP` | hypertext transfer protocol |
| `LED` | light-emitting diode |
| `LLMNR` | link-local multicast name resolution — a second name protocol `systemd-resolved` answers by default, independently of `mDNS` |
| `LTS` | long-term support — a distribution release kept supported for years, as in Ubuntu 22.04 LTS, the image build host |
| `mDNS` | multicast domain name system |
| `SDK` | software development kit — here the Zephyr toolchain bundle the coprocessor firmware is compiled with |
| `TCP` | transmission control protocol |
| `UDP` | user datagram protocol |
| `URL` | uniform resource locator |
| `USB` | universal serial bus |

## Boot and storage

Terms that appear in the bootloader and image work.

| Term | Expansion |
|---|---|
| `EEPROM` | electrically erasable programmable read-only memory |
| `FAT` | file allocation table — the filesystem of the boot partition |
| `FIT` | flattened image tree — u-boot's container holding a kernel, its device trees and the signatures over them |
| `GPT` | globally unique identifier partition table — the partition table the SD card carries, where the eMMC carries an `MBR`; both are read by this loader |
| `MBR` | master boot record — the partition table SPL scans for a bootable entry |
| `MMC` | multimedia card — the interface the onboard eMMC and an SD card share |
| `kmsg` | kernel messages — the kernel log; also the name of the persistent store's record of a kernel oops |
| `NAND` | not-and — the gate type the flash cell array is named for, and so a kind of flash memory |
| `pmsg` | persistent message — what user space writes to `/dev/pmsg0` for the persistent store to keep across a reset |
| `pstore` | persistent store — the Linux facility that keeps kernel log and oops records across a reset; here `pstore_blk`, backed by a file on the data partition |
| `UTC` | coordinated universal time — the board's clock and its file timestamps; the build host and the gate records keep US Pacific time |
| `SATA` | serial advanced technology attachment — the disk interface |
| `SD` | secure digital — the removable card this board can also boot from |
| `SPL` | secondary program loader — u-boot's first stage, which loads the rest |
| `CI` | continuous integration, the GitHub Actions workflow in `.github/workflows/ci.yml` |
| `GCC` | GNU Compiler Collection, the host's own compiler, for `tests/native/run.sh` |
