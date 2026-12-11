/*
 * imxm4ctl - run a bare-metal image on the i.MX 8M Mini's own Cortex-M4 from
 * Linux through /dev/mem, with no device-tree node, and measure its clock.
 *
 * SPDX-License-Identifier: MIT
 *
 *   imxm4ctl status
 *   imxm4ctl run <image.bin> <mux> <post_div> <seconds>
 *   imxm4ctl dump                    print m4probe's report from data TCM
 *   imxm4ctl stop [clock_root_hex]   hold the core; restore the clock root
 *
 * Addresses and bits as the Linux drivers for this part use them, not read
 * from the reference manual: the M4 reset register (0x3039000C) with the
 * bits of drivers/remoteproc/imx_rproc.c for this family, and the M4 clock
 * root at 0x30388080, as drivers/clk/imx/clk-imx8mm.c has it. Proved on the
 * board: docs/MEASURED.md, "the i.MX's own Cortex-M4 runs".
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define SRC_BASE      0x30390000u
#define SRC_M4RCR     0x0Cu
#define M4_ENABLE     (1u << 3)
#define M4P_RST       (1u << 2)
#define M4C_RST       (1u << 1)
#define M4C_HOLD      (1u << 0)
#define M4_MASK       0xFu
#define M4_START      (M4_ENABLE | M4P_RST | M4C_RST)
#define M4_STOP       (M4_ENABLE | M4C_RST | M4C_HOLD)

#define CCM_BASE      0x30388000u   /* target root registers */
#define M4_ROOT       0x80u
#define ROOT_ENABLE   (1u << 28)

#define TCML_BASE     0x007E0000u   /* code TCM, A53 view */
#define TCMU_BASE     0x00800000u   /* data TCM, A53 view */
#define TCM_BYTES     0x20000u
#define SHARED_OFF    0x1F000u

static const char *MUX[8] = {
	"osc_24m", "sys_pll2_200m", "sys_pll2_250m", "sys_pll1_266m",
	"sys_pll1_800m", "audio_pll1_out", "video_pll1_out", "sys_pll3_out"
};

static int memfd;

static volatile uint32_t *map(uint32_t base, size_t len)
{
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, memfd,
		       base);
	if (p == MAP_FAILED) {
		perror("mmap");
		exit(1);
	}
	return p;
}

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void show(volatile uint32_t *src, volatile uint32_t *ccm)
{
	uint32_t r = src[SRC_M4RCR / 4];
	uint32_t c = ccm[M4_ROOT / 4];
	printf("SRC_M4RCR   0x%08x  enable %u, core held %u\n", r,
	       !!(r & M4_ENABLE), !!(r & M4C_HOLD));
	printf("M4 root     0x%08x  enable %u, source %s, divide by %u\n",
	       c, !!(c & ROOT_ENABLE), MUX[(c >> 24) & 7], (c & 7) + 1);
}

int main(int argc, char **argv)
{
	volatile uint32_t *src, *ccm;

	if (argc < 2) {
		fprintf(stderr, "usage: status | run img mux post s | stop\n");
		return 2;
	}
	memfd = open("/dev/mem", O_RDWR | O_SYNC);
	if (memfd < 0) {
		perror("/dev/mem");
		return 1;
	}
	src = map(SRC_BASE, 0x1000);
	ccm = map(CCM_BASE, 0x1000);
	show(src, ccm);

	if (!strcmp(argv[1], "stop")) {
		src[SRC_M4RCR / 4] = (src[SRC_M4RCR / 4] & ~M4_MASK) | M4_STOP;
		usleep(1000);
		if (argc > 2)
			ccm[M4_ROOT / 4] = (uint32_t)strtoul(argv[2], NULL, 16);
		else
			ccm[M4_ROOT / 4] &= ~ROOT_ENABLE;
		printf("stopped: core held in reset, clock root %s\n",
		       argc > 2 ? "restored" : "gated");
		show(src, ccm);
		return 0;
	}
	if (!strcmp(argv[1], "dump")) {
		/* m4probe's report: n, finished, done marker, then 4 words a
		 * probe from word 8. Only while the M4's clock is on. */
		if (!(ccm[M4_ROOT / 4] & ROOT_ENABLE)) {
			printf("M4 clock off: data TCM not read\n");
			return 1;
		}
		volatile uint32_t *sh = map(TCMU_BASE, TCM_BYTES) + SHARED_OFF / 4;
		uint32_t n = sh[3] > 64 ? 64 : sh[3];
		printf("probes %u, finished %u, %s\n", sh[3], sh[4],
		       sh[5] == 0x454E4F44u ? "done" : "NOT done");
		for (uint32_t i = 0; i < n && i < sh[4]; i++) {
			volatile uint32_t *e = sh + 8 + 4 * i;
			if (e[2])
				printf("  0x%08x  FAULT  status 0x%08x%s%s\n", e[0],
				       e[3], e[3] & (1u << 9) ? " precise" : "",
				       e[3] & (1u << 10) ? " imprecise" : "");
			else
				printf("  0x%08x  read   0x%08x\n", e[0], e[1]);
		}
		return 0;
	}
	if (strcmp(argv[1], "run") || argc < 6)
		return argc < 6 && !strcmp(argv[1], "status") ? 0 : 2;

	unsigned mux = atoi(argv[3]) & 7, post = (atoi(argv[4]) - 1) & 7;
	double secs = atof(argv[5]);

	/* Hold the core, then clock the platform: TCM is reached through the
	 * M4 platform, so it is not touched until its clock runs. */
	src[SRC_M4RCR / 4] = (src[SRC_M4RCR / 4] & ~M4_MASK) | M4_STOP;
	usleep(1000);
	uint32_t c = ccm[M4_ROOT / 4];
	c &= ~((7u << 24) | (7u << 16) | 7u);
	ccm[M4_ROOT / 4] = c | ROOT_ENABLE | (mux << 24) | post;
	usleep(1000);
	show(src, ccm);

	FILE *f = fopen(argv[2], "rb");
	if (!f) {
		perror(argv[2]);
		return 1;
	}
	static uint32_t img[TCM_BYTES / 4];
	size_t n = fread(img, 1, sizeof(img), f);
	fclose(f);
	volatile uint32_t *tcml = map(TCML_BASE, TCM_BYTES);
	volatile uint32_t *tcmu = map(TCMU_BASE, TCM_BYTES);
	volatile uint32_t *sh = tcmu + SHARED_OFF / 4;
	for (size_t i = 0; i < (n + 3) / 4; i++)
		tcml[i] = img[i];
	for (size_t i = 0; i < (n + 3) / 4; i++)
		if (tcml[i] != img[i]) {
			printf("TCM readback differs at word %zu\n", i);
			return 1;
		}
	for (int i = 0; i < 8; i++)
		sh[i] = 0;
	printf("loaded %zu bytes, read back equal; sp 0x%08x pc 0x%08x\n", n,
	       img[0], img[1]);

	src[SRC_M4RCR / 4] = (src[SRC_M4RCR / 4] & ~M4_MASK) | M4_START;
	usleep(200000);
	show(src, ccm);
	printf("magic 0x%08x (want 0x4b4f344d), word 4 0x%08x (m4spin: CPUID)\n",
	       sh[0], sh[4]);
	if (sh[0] != 0x4B4F344Du)
		return 1;

	double t0 = now();
	uint32_t c0 = sh[1], n0 = sh[2];
	double t0b = now();
	usleep((useconds_t)(secs * 1e6));
	double t1 = now();
	uint32_t c1 = sh[1], n1 = sh[2];
	double t1b = now();
	double dt = ((t1 + t1b) - (t0 + t0b)) / 2.0;
	printf("over %.6f s: %u cycles = %.3f MHz; %u loops = %.3f M/s, "
	       "%.2f cycles a loop\n", dt, c1 - c0, (c1 - c0) / dt / 1e6,
	       n1 - n0, (n1 - n0) / dt / 1e6,
	       (double)(c1 - c0) / (double)(n1 - n0));
	printf("read windows %.1f us and %.1f us\n", (t0b - t0) * 1e6,
	       (t1b - t1) * 1e6);
	return 0;
}
