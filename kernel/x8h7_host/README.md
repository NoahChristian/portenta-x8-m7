# The host's bridge modules

Nine Linux kernel modules for the application processor's end of the
inter-chip link to the STM32H747, written for this project under the MIT
license. They replace Arduino's GPL modules of the same names, and keep every
name a user program, a device tree or a script depends on: the module names,
the `portenta,x8h7*` compatible strings, the 46 parameters under
`/sys/module/x8h7_drv/parameters/`, and the device nodes.

| Module | Peripheral | What Linux gets |
|---|---|---|
| `x8h7_drv` | the link | the exchange, the check word, back pressure, the fallback |
| `x8h7_ui` | `0x0A` | `/dev/x8h7_ui`, the byte pipe |
| `x8h7_h7` | `0x09` | `/sys/kernel/x8h7_firmware/`, `/dev/x8h7_h7` |
| `x8h7_adc` | `0x01` | `iio:device0`, eight inputs |
| `x8h7_pwm` | `0x02` | a PWM chip |
| `x8h7_can` | `0x03`, `0x04` | `can0`, `can1` |
| `x8h7_uart` | `0x05` | `/dev/ttyX0` |
| `x8h7_rtc` | `0x06` | an RTC with an alarm |
| `x8h7_gpio` | `0x07` | a GPIO chip with interrupts |

`x8h7_core.h` is the interface between the link module and the others.
Reasoning, cited from the comments, is in `docs/notes/kernel/x8h7_host.md`.

## License

MIT, as `LICENSE` here says; each module declares `Dual MIT/GPL` so the
kernel lets it use the functions it exports only to GPL-compatible modules.
`docs/PROVENANCE.md` records what was read to write them: it is a rewrite by
people who had read Arduino's driver, not a clean-room one.

## Building

Through the image build: the layer `kernel/meta-portenta-x8-m7` builds
`x8h7.bb` from this directory, in place of the vendor's recipe.

```
bitbake x8h7
```

Or directly against the image's kernel tree, which is quicker and is what a
compile check uses:

```
bash kernel/build_x8h7_host.sh                 all nine
bash kernel/build_x8h7_host.sh x8h7_drv x8h7_ui
```

Either way the modules install with `kernel/deploy_x8h7_modules.py`, and the
link has to pass `tools/linkcheck.py` and `tools/linklen.py` before any
measurement taken through them is believed.
