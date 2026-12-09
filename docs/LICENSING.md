# Licensing

## Where the boundary falls

This tree is MIT except for one place, with its own `LICENSE` saying so:

- **`kernel/spi-imx/`**, patches to the Linux kernel's
  `drivers/spi/spi-imx.c`, which is GPL-2.0-or-later (GNU General Public
  License version 2 or later). A patch to a copyleft work travels under it,
  and there is no MIT form of a change to the kernel's own driver.

It is a diff applied during an image build; nothing in it is linked into or
shipped with the MIT host tools.

**The host's bridge modules are MIT since 2026-12-08.** Until then the
application processor ran Arduino's GPL-2.0 x8h7 modules with this project's
30 patches applied, kept in `kernel/x8h7/`. Those were replaced by
`kernel/x8h7_host/`, this project's own nine modules, written for the
purpose; the patch series was removed from the tree and survives only in its
history, under the license it was published with. Each new module declares
`MODULE_LICENSE("Dual MIT/GPL")`, which is how a module with a permissive
license tells the kernel it may use the functions exported only to
GPL-compatible code. How they were written, and what was read to write them,
is in `docs/PROVENANCE.md`, "The host modules, rewritten".

**The boundary is the binary**, and **this paragraph used to say the M7 image
was the GPL side of it.** That was written while
the M7 was going to be a fork of the vendor's GPL-3.0 firmware. It is not:
since the Zephyr decision the M7 image is one statically linked bare-metal
binary built from this tree's own MIT sources and Zephyr's permissive ones,
with nothing copyleft compiled into it. The GPL side of the boundary is
`kernel/spi-imx/`, which builds into the Linux kernel on the other processor.

The host tools are separate programs in separate processes talking through a
device node, and the M4 firmware is a separate binary in a separate flash bank
on a separate core.

Copyleft triggers on distribution, not on use, so a bench proof of concept that
is never conveyed to anyone carries no obligation at all.

A `shared/` directory compiled into both coprocessor images is therefore an
ordinary MIT-to-MIT arrangement rather than the mixed one described before. It
is recorded here so that it stays a decision rather than becoming a discovery,
and so the next reader does not go looking for the GPL binary this section
named.

## The short form

MIT, except `kernel/spi-imx/` (GPL-2.0-or-later), patches to the kernel's
serial peripheral interface controller driver — a patch to a copyleft work
travels under it. See the section above, and the `LICENSE` in that directory.

**There is no GPL-3.0 code here.** An earlier version of this line named an
`m7-fw/` directory for a fork of the vendor's GPL-3.0 firmware. That fork was
not taken: the coprocessor firmware is ours, written against the published wire
format - **not clean-room**, as `docs/PROVENANCE.md` sets out - and the
directory has never existed. A license note naming a directory that is not in
the tree tells a reader to look for a boundary they cannot find.
