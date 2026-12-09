# Notes on `m7/src/p_uart.c`

Design reasoning and history moved out of the source's comments. The source
keeps what each piece does and the constraint that keeps it correct; each
heading here is the name a comment in the source cites.

## Rings, the status window and pins

The wire in full, from the host's module (interface fact;
docs/**provenance**.md):

```
0x10 configure  4 bytes, one little-endian word:
                  bits 3..0  data bits (7 or 8)
                  bits 5..4  stop bits (1 or 2)
                  bits 7..6  parity: 0 even, 1 odd, 2 none
                  bit  8     hardware flow control
                  bits 31..9 baud rate
0x01 data       bytes to transmit, host to here; bytes received,
                here to host, same opcode
0x02 status     here to host only, 13 bytes:
                  byte 0      bit 0 set when the transmit ring is empty
                  bytes 1-4   transmit ring size in bytes
                  bytes 5-8   bytes accepted from the host since boot,
                              counting any the ring had no room for
                  bytes 9-12  bytes taken out of the ring since boot
                all little-endian. Defined by this project: the host's
                module named the opcode and stored its first byte, and
                nothing sent it.
```

Which universal synchronous/asynchronous receiver/transmitter (USART) and
which pins: USART2, transmit PD5, receive PD6, request to send PD4, clear to
send PD3 - the board's pinout. Set in the application overlay.

**Two rings**, because neither side may wait for the other. The host's writes
arrive a subframe at a time, and at 9600 baud a full subframe takes a quarter
of a second to leave. So writes land in a transmit ring the interrupt drains,
and a write that does not fit is **counted**, not blocked on. Received bytes land
in a receive ring the interrupt fills and the peripheral thread empties into
subframes.

**Back pressure is a window the host keeps**, from the status above. The host
sends only while what it has sent, less what this side reports taken, is under
the ring's size, so a host that keeps to it never overfills the ring. Without
it a single 20000-byte write at 115200 baud overflowed the ring and lost all
but 4226 bytes, measured 2026-12-08.

The counts run from boot and are never reset, so a status lost or sent twice
changes nothing: the next one carries the whole state. A status goes out when
the host configures the port, at boot, each time another UART_TX_REPORT_BYTES
have been taken, and when the ring runs empty. The last is what lets a host
whose window is full always resume: the ring empties, and that is reported.
