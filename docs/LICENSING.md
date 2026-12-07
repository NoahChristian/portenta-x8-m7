# Licensing

## Where the boundary falls

This tree is MIT except for one place, which has its own `LICENSE` saying so:

- **`kernel/x8h7/`**, the patch series for the vendor's Linux kernel modules,
  which is GPL-2.0-or-later because those modules are. These are diffs against
  out-of-tree kernel modules, applied during an image build; nothing in them is
  linked into or shipped with the MIT host tools.

**The boundary is the binary**, and **this paragraph used to say the M7 image
was the GNU General Public License (GPL) side of it.** That was written while
the M7 was going to be a fork of the vendor's GPL-3.0 firmware. It is not:
since the Zephyr decision the M7 image is one statically linked bare-metal
binary built from this tree's own MIT sources and Zephyr's permissive ones,
with nothing copyleft compiled into it. The GPL side of the boundary is
`kernel/x8h7/` alone, which builds into Linux kernel modules on the other
processor.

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

MIT, except `kernel/x8h7/` (GPL-2.0-or-later), which holds patches to the
vendor's Linux kernel modules — a patch to a copyleft work travels under it.
See the section above, and the `LICENSE` file in `kernel/x8h7/`.

**There is no GPL-3.0 code here.** An earlier version of this line named an
`m7-fw/` directory for a fork of the vendor's GPL-3.0 firmware. That fork was
not taken: the coprocessor firmware is ours, written against the published wire
format - **not clean-room**, as `docs/PROVENANCE.md` sets out - and the
directory has never existed. A license note naming a directory that is not in
the tree tells a reader to look for a boundary they cannot find.
