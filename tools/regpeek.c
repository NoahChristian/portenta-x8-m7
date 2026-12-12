/* SPDX-License-Identifier: MIT
 *
 * Read 32-bit words at physical addresses through a /dev/mem mapping, for a
 * board image with no devmem2. Read only. Runs on the board, as root.
 *
 *   aarch64-linux-gnu-gcc -O2 -Wall -static -o regpeek tools/regpeek.c
 *   regpeek 30840008 3084001c        (hex, 4-byte aligned)
 *
 * A mapping, because on arm64 a read() of /dev/mem reaches only RAM and
 * fails on a device register with "Bad address". docs/MEASURED.md, "the
 * stock bus clock, measured". tools/board/ecspi_divider_board.py reads the
 * link controller's registers through it.
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	int fd = open("/dev/mem", O_RDONLY | O_SYNC);

	if (fd < 0) {
		perror("open /dev/mem");
		return 2;
	}
	for (int i = 1; i < argc; i++) {
		unsigned long a = strtoul(argv[i], NULL, 16);
		unsigned long base = a & ~0xFFFUL;
		void *p;

		if (a & 3) {
			fprintf(stderr, "0x%08lx: not 4-byte aligned\n", a);
			return 2;
		}
		p = mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, base);
		if (p == MAP_FAILED) {
			fprintf(stderr, "0x%08lx: ", a);
			perror("mmap");
			return 2;
		}
		printf("0x%08lx 0x%08x\n", a,
		       *(volatile uint32_t *)((char *)p + (a - base)));
		munmap(p, 0x1000);
	}
	close(fd);
	return 0;
}
