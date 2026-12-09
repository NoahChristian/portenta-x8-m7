/*
 * Bringing the transport up: clocks, pins, the direct memory access
 * channels and the thread. Split from x8h7_slave.c.
 *
 * SPDX-License-Identifier: MIT
 *
 * See docs/notes/m7/x8h7_slave.md, "Transport design and history".
 */

#include "x8h7_slave_priv.h"

/* ---------------------------------------------------------------- startup */

PINCTRL_DT_DEFINE(BUS_NODE);

static int configure_peripheral(void)
{
	SPI_TypeDef *spi = SPI_REG;
	struct stm32_pclken pclken[] = STM32_DT_CLOCKS(BUS_NODE);
	const struct device *clk = DEVICE_DT_GET(STM32_CLOCK_CONTROL_NODE);
	int rc;

	/*
	 * The bus clock, and then the kernel clock source. The second entry
	 * matters: the silicon's device tree points this peripheral's kernel
	 * clock at a phase-locked loop, this board runs none, and selecting an
	 * absent source is what made the stock driver refuse to initialize at
	 * all. The board device tree re-points it; this applies that choice.
	 */
	rc = clock_control_on(clk, (clock_control_subsys_t)&pclken[0]);
	if (rc < 0) {
		return rc;
	}
	if (ARRAY_SIZE(pclken) > 1) {
		rc = clock_control_configure(clk,
					     (clock_control_subsys_t)&pclken[1],
					     NULL);
		if (rc < 0) {
			return rc;
		}
	}

	rc = pinctrl_apply_state(PINCTRL_DT_DEV_CONFIG_GET(BUS_NODE),
				 PINCTRL_STATE_DEFAULT);
	if (rc < 0) {
		return rc;
	}

	program_peripheral(spi);
	return 0;
}
static int configure_dma(void)
{
	/*
	 * THE RULE THE FRAMEWORK ENFORCES AT RUN TIME, ASSERTED AT BUILD TIME.
	 *
	 * It refuses a configuration whose burst length is not a whole number
	 * of elements, and that refusal reaches nobody: this function returns
	 * -EIO, the caller returns it, and the part comes up with an unarmed
	 * engine and no fault - which looks like a dead wire from every other
	 * vantage point. Stating it here turns the same mistake into a build
	 * failure that names the two numbers.
	 */
	BUILD_ASSERT(XCHG_BURST_BYTES % X8H7_WORD_BYTES == 0u,
		     "the burst length must be a whole number of elements, or "
		     "the engine configuration is refused and the part comes "
		     "up unarmed with nothing to report");

	if (!device_is_ready(dma_tx_dev) || !device_is_ready(dma_rx_dev)) {
		return -ENODEV;
	}

	/*
	 * Configured ONCE, here. Everything on the arming path afterwards is
	 * `dma_reload`, which changes address and length on an already
	 * configured channel. That distinction is the point of this file: a
	 * full reconfiguration between exchanges does not finish before the
	 * controller's next falling edge, so the exchange after it opens with
	 * an unarmed engine.
	 */
	tx_block.source_address = (uint32_t)&tx_arena[0];
	tx_block.dest_address = (uint32_t)LL_SPI_DMA_GetTxRegAddr(SPI_REG);
	tx_block.block_size = X8H7_HDR_BYTES;
	tx_block.source_addr_adj = DMA_ADDR_ADJ_INCREMENT;
	tx_block.dest_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;

	tx_cfg.dma_slot = DMA_TX_SLOT;
	tx_cfg.channel_direction = MEMORY_TO_PERIPHERAL;
	/*
	 * THE ELEMENT SIZE FOLLOWS THE PERIPHERAL'S DATA WIDTH, and it has to.
	 *
	 * The peripheral presents one word per data register access at a
	 * 32-bit width, so an engine configured for single bytes would read a
	 * quarter of each word and the transfer would be silently wrong rather
	 * than refused. These were 1 while the width was 8 bits.
	 *
	 * X8H7_WORD_BYTES rather than a literal 4, so a width change moves
	 * both this and the length arithmetic from one constant.
	 */
	tx_cfg.source_data_size = X8H7_WORD_BYTES;
	tx_cfg.dest_data_size = X8H7_WORD_BYTES;
	/*
	 * THE BURST LENGTH IS IN BYTES, NOT IN TRANSFERS. The framework
	 * refuses a burst that is not a whole number of elements:
	 *
	 *     if (z_burst % z_size != 0) { return -ENOTSUP; }
	 *
	 * and that refusal leaves the part unarmed with nothing to report.
	 * Written as the element size so the quotient is 1, single transfers,
	 * whatever the width becomes.
	 *
	 * See docs/notes/m7/x8h7_slave.md, "The burst length is in bytes".
	 */
	tx_cfg.source_burst_length = XCHG_BURST_BYTES;
	tx_cfg.dest_burst_length = XCHG_BURST_BYTES;
	tx_cfg.block_count = 1;
	tx_cfg.head_block = &tx_block;
	tx_cfg.complete_callback_en = 0;

	rx_block.source_address = (uint32_t)LL_SPI_DMA_GetRxRegAddr(SPI_REG);
	rx_block.dest_address = (uint32_t)&rx_arena[0];
	rx_block.block_size = X8H7_HDR_BYTES;
	rx_block.source_addr_adj = DMA_ADDR_ADJ_NO_CHANGE;
	rx_block.dest_addr_adj = DMA_ADDR_ADJ_INCREMENT;

	rx_cfg.dma_slot = DMA_RX_SLOT;
	rx_cfg.channel_direction = PERIPHERAL_TO_MEMORY;
	/* The same word width as the transmit side above, for the same
	 * reason: the peripheral moves a word per access now. */
	rx_cfg.source_data_size = X8H7_WORD_BYTES;
	rx_cfg.dest_data_size = X8H7_WORD_BYTES;
	/* Bytes, like the transmit side above and for the same reason. */
	rx_cfg.source_burst_length = XCHG_BURST_BYTES;
	rx_cfg.dest_burst_length = XCHG_BURST_BYTES;
	rx_cfg.block_count = 1;
	rx_cfg.head_block = &rx_block;
	rx_cfg.complete_callback_en = 0;

	if (dma_config(dma_tx_dev, DMA_TX_CHANNEL, &tx_cfg) < 0) {
		return -EIO;
	}
	if (dma_config(dma_rx_dev, DMA_RX_CHANNEL, &rx_cfg) < 0) {
		return -EIO;
	}
	return 0;
}

int x8h7_bus_start(void)
{
	struct x8h7x_arm first;
	uint32_t stride = 0;
	uint8_t depth;
	int rc;

	/*
	 * CARVE BEFORE ANYTHING ELSE, because `configure_dma` below hands the
	 * engine an address out of the arena and the first arming hands it a
	 * slot. A build whose arena cannot hold two slots at the boot length
	 * is a build that cannot run at all, so it is refused here rather than
	 * left to arm a null pointer.
	 */
	/*
	 * CARVED FOR THE CEILING, NOT FOR THE LENGTH AT BOOT, so that the
	 * division holds for every length that can ever come into force. A
	 * division made for the boot length would have to change when the
	 * length did, and that is the thing that cannot be made safe - see
	 * the note in `arm_or_park`.
	 */
	/* The ceiling in BYTES, and the 16-bit casts that used to be here
	 * truncated 65536 to zero - which carves nothing and reports it as a
	 * depth of zero, so the failure at least announced itself. */
	depth = rx_carve_plan(X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES, &stride);
	if (depth == 0u) {
		return -ENOMEM;
	}
	rx_carve_apply(X8H7X_EXCHANGE_MAX_WORDS * X8H7_WORD_BYTES, depth, stride);

	rc = configure_peripheral();
	if (rc < 0) {
		return rc;
	}

#if X8H7_DWT_LSU
	/* Before the first arming, which is the first thing measured. */
	dwt_lsu_init();
#endif

	rc = configure_dma();
	if (rc < 0) {
		return rc;
	}

	if (!gpio_is_ready_dt(&nss)) {
		return -ENODEV;
	}
#if HAVE_REQ_LINE
	if (!gpio_is_ready_dt(&req_line)) {
		return -ENODEV;
	}
	/* Refused rather than skipped: a flow-control line that was never
	 * configured reads as "always clear to send" at the controller, so a
	 * silent failure here would remove the back pressure and leave the
	 * drop path exactly as it was, with nothing said. */
	if (!gpio_is_ready_dt(&flow_line)) {
		return -ENODEV;
	}
	if (gpio_pin_configure_dt(&flow_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}

	if (gpio_pin_configure_dt(&req_line, GPIO_OUTPUT_INACTIVE) < 0) {
		return -EIO;
	}
#endif

	/*
	 * BUILD BEFORE ARMING. The controller can clock an exchange at any
	 * moment after this point, and an unbuilt buffer would be transmitted
	 * as a superframe whose header and body disagree - which nothing in
	 * this protocol can detect, since its only checksum covers the length.
	 */
	/* Nothing to ask for yet: the request line is for a reply waiting to
	 * go out, and at startup there is none. */
	(void)build_into(0);
	x8h7x_init(&xchg, &first);
	/*
	 * The ring takes the minimum at init, because it owns no memory and
	 * cannot know what the carve above produced. Told here, before the
	 * first arming, so the depth in force and the slots that exist are the
	 * same number from the first exchange onward.
	 */
	if (x8h7x_rx_depth(&xchg, rx_slots) != 1) {
		return -EINVAL;
	}
	if (x8h7x_tx_depth(&xchg, rx_slots) != 1) {
		return -EINVAL;
	}

	/*
	 * The edge, configured WITHOUT touching the pin's mode. Note there is
	 * no `gpio_pin_configure_dt` on this pin anywhere in this file: that
	 * call would re-mux it from slave-select to a plain input and take the
	 * framing away from the peripheral. Checked in `gpio_stm32.c`, which
	 * programs only the interrupt controller here.
	 */
#if X8H7_NSS_IRQ
	gpio_init_callback(&nss_cb, nss_rising, BIT(nss.pin));
	rc = gpio_add_callback(nss.port, &nss_cb);
	if (rc < 0) {
		return rc;
	}
	/*
	 * THE PHYSICAL rising edge, which is chip select being released.
	 *
	 * `GPIO_INT_EDGE_RISING` does not carry `GPIO_INT_LEVELS_LOGICAL`, and
	 * the framework applies the active-low inversion only when that bit is
	 * present - so declaring this pin active-low in the device tree does
	 * not flip the trigger. Confirmed in silicon rather than read off the
	 * header: `EXTI_RTSR1` bit 15 set, `EXTI_FTSR1` bit 15 clear.
	 */
	rc = gpio_pin_interrupt_configure_dt(&nss, GPIO_INT_EDGE_RISING);
	if (rc < 0) {
		return rc;
	}
#else
	/*
	 * NOT CONFIGURED AT ALL, rather than configured and ignored. See
	 * X8H7_NSS_COUNT: this edge arrives once per 32-bit word, so the
	 * handler ran 196,500 times a second at the fallback length to keep a
	 * counter no decision reads.
	 *
	 * THE PIN IS STILL AN INPUT AND IS STILL READ. `stall_reason` samples
	 * its level, and nothing here re-muxes it - the note above is about
	 * why there is no `gpio_pin_configure_dt` on this pin anywhere in this
	 * file. Only the interrupt is gone.
	 *
	 * AND BECAUSE IT IS NEVER CONFIGURED, ITS ACTIVE-LOW FLAG IS NEVER
	 * APPLIED: `gpio_pin_get_dt` on it returns the physical level. Read it
	 * raw and treat low as asserted, as `stall_reason` now does.
	 */
#endif

	/*
	 * The peripheral's own interrupt, which is what drives the exchange
	 * cycle. Connected before the first arming, because `arm_exchange`
	 * enables the completion interrupt and a pending one with no handler
	 * installed would fault.
	 */
	IRQ_CONNECT(DT_IRQN(BUS_NODE), DT_IRQ(BUS_NODE, priority),
		    x8h7_spi_isr, NULL, 0);
	irq_enable(DT_IRQN(BUS_NODE));

	arm_or_park(&first);

	k_thread_create(&slave_thread, slave_stack,
			K_THREAD_STACK_SIZEOF(slave_stack), slave_loop,
			NULL, NULL, NULL, SLAVE_PRIORITY, 0, K_NO_WAIT);
	k_thread_name_set(&slave_thread, "x8h7_slave");
	return 0;
}
