// SPDX-License-Identifier: GPL-2.0-only
#include <linux/clk.h>
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>

#include <dt-bindings/clock/mediatek,mt6833-clk.h>

#include "camellia-receiver-probe.h"

#define CAMELLIA_MIPI_SIZE 0x8000
#define CAMELLIA_MIPI_ANALOG_SIZE 0x6000

#define SENINF3_CSI2_IRQ_STATUS	0x2ac8
#define SENINF3_CSI2_PACKET_COUNT 0x2adc
#define SENINF_MUX0_SIZE	0x0d30
#define SENINF_CAM_MUX_IRQ	0x04a8
#define SENINF_CAM_MUX_EN	0x0410
#define SENINF_CAM_MUX_CTRL(n)	(0x0420 + 4 * (n))
#define SENINF_CAM_MUX_CHK(n)	(0x0500 + 16 * (n))
#define CAMSV_STRIDE		0x1000
#define CAMSV_CAPTURE_PORT	4
#define CAMSV_LARB_PORT		6
#define CAMSV_CAPTURE_OFFSET	((CAMSV_CAPTURE_PORT - 3) * CAMSV_STRIDE)
#define CAMSV_MODULE_EN		0x0010
#define CAMSV_INT_EN		0x0018
#define CAMSV_IRQ_STATUS	0x001c
#define CAMSV_IRQ_DMA_ERROR	(BIT(16) | BIT(17))
#define CAMSV_SW_CTL		0x0020
#define CAMSV_DB_CTL		0x002c
#define CAMSV_CLK_EN		0x0030
#define CAMSV_PACK_CFG		0x004c
#define CAMSV_TG_SEN_MODE	0x0130
#define CAMSV_TG_VF_CON		0x0134
#define CAMSV_TG_GRAB_PXL	0x0138
#define CAMSV_TG_GRAB_LIN	0x013c
#define CAMSV_TG_PATH_CFG	0x0148
#define CAMSV_TG_STATE		0x016c
#define CAMSV_TG_TIMESTAMP	0x01a0
#define CAMSV_DMA_BASE		0x0420
#define CAMSV_DMA_OFFSET	0x0428
#define CAMSV_DMA_XSIZE		0x0430
#define CAMSV_DMA_YSIZE		0x0434
#define CAMSV_DMA_STRIDE	0x0438
#define CAMSV_DMA_CON		0x043c
#define CAMSV_DMA_CON2		0x0440
#define CAMSV_DMA_CON3		0x0444
#define CAMSV_DMA_CROP		0x0448
#define CAMSV_DMA_EN		0x0800
#define CAMSV_FRAME_HEADER	0x0804
#define CAMSV_FBC_IMGO_CTL1	0x0a00
#define CAMSV_FBC_IMGO_CTL2	0x0a04
#define CAMSV_FBC_WRITE_COUNT	GENMASK(15, 8)
#define CAMSV_FMT_SEL		0x0014
#define CAMSV_FRAME_WIDTH	CAMELLIA_RAW_WIDTH
#define CAMSV_FRAME_HEIGHT	CAMELLIA_RAW_HEIGHT
#define CAMSV_FRAME_LINE_BYTES	(CAMELLIA_RAW_WIDTH * 5 / 4)
#define CAMSV_FRAME_STRIDE	CAMELLIA_RAW_STRIDE
#define CAMSV_DMA_BUS_BYTES	8
#define CAMSV_FRAME_DATA_SIZE	(CAMSV_FRAME_STRIDE * CAMSV_FRAME_HEIGHT)
#define CAMSV_FRAME_HEADER_OFFSET ALIGN(CAMSV_FRAME_DATA_SIZE, SZ_4K)
#define CAMSV_FRAME_ALLOC_SIZE	(CAMSV_FRAME_HEADER_OFFSET + SZ_64K)
#define SMI_BUS_SEL		0x0220
#define SMI_LARB_OSTD(port)	(0x0200 + 4 * (port))
#define SMI_LARB_NONSEC(port)	(0x0380 + 4 * (port))
#define SMI_LARB_MON_EN		0x0400
#define SMI_LARB_MON_CLR		0x0404
#define SMI_LARB_MON_PORT	0x0408
#define SMI_LARB_MON_CON		0x040c
#define SMI_LARB_MON_REQ_CNT	0x0414
#define SMI_LARB_MON_BEAT_CNT	0x0418
#define SMI_LARB_MON_BYTE_CNT	0x041c

static unsigned int dma_bits = 32;
module_param(dma_bits, uint, 0444);
static bool timing_only;
module_param(timing_only, bool, 0444);
static unsigned int cam_mux = 6;
module_param(cam_mux, uint, 0444);

enum camellia_reg_block {
	CAMELLIA_MIPI,
	CAMELLIA_SENINF,
	CAMELLIA_CAMSV,
};

struct camellia_receiver_reg {
	enum camellia_reg_block block;
	u16 offset;
	u32 keep;
	u32 value;
};

#include "camellia-dphy-setup.h"

static const struct camellia_receiver_reg camellia_camsv_tg_setup[] = {
	{ CAMELLIA_CAMSV, CAMSV_MODULE_EN, ~(BIT_U32(0) | BIT_U32(30)), BIT(0) | BIT(30) },
	{ CAMELLIA_CAMSV, CAMSV_INT_EN, 0, 0x31871 },
	{ CAMELLIA_CAMSV, CAMSV_TG_GRAB_PXL, 0, CAMSV_FRAME_WIDTH << 16 },
	{ CAMELLIA_CAMSV, CAMSV_TG_GRAB_LIN, 0, CAMSV_FRAME_HEIGHT << 16 },
	{ CAMELLIA_CAMSV, CAMSV_TG_PATH_CFG, 0, 0x1000 },
	{ CAMELLIA_CAMSV, CAMSV_TG_VF_CON, ~BIT_U32(0), 0 },
	{ CAMELLIA_CAMSV, CAMSV_TG_SEN_MODE, ~(BIT_U32(0) | BIT_U32(1)), 0 },
};

static const u32 additional_cam_clocks[] = {
	CLK_CAM_M_CAM, CLK_CAM_M_CAMTG, CLK_CAM_M_CAMSV2, CLK_CAM_M_CAMSV3,
};

static const struct camellia_receiver_reg camellia_camsv_dma_setup[] = {
	{ CAMELLIA_CAMSV, CAMSV_FMT_SEL, 0, 1 },
	{ CAMELLIA_CAMSV, CAMSV_MODULE_EN, ~(BIT_U32(2) | BIT_U32(3)), BIT(2) },
	{ CAMELLIA_CAMSV, CAMSV_PACK_CFG, ~GENMASK_U32(4, 0), 9 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_OFFSET, 0, 0 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_BASE, 0, 0 },
	{ CAMELLIA_CAMSV, CAMSV_FRAME_HEADER, 0, 0 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_XSIZE, 0, CAMSV_FRAME_LINE_BYTES - 1 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_YSIZE, 0, CAMSV_FRAME_HEIGHT - 1 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_STRIDE, 0, BIT(27) |
	  ((CAMSV_DMA_BUS_BYTES - 1) << 16) | CAMSV_FRAME_STRIDE },
	{ CAMELLIA_CAMSV, CAMSV_DMA_CON, 0, 0x80000080 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_CON2, 0, 0x00400030 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_CON3, 0, 0x00200010 },
	{ CAMELLIA_CAMSV, CAMSV_DMA_CROP, 0, 0 },
	{ CAMELLIA_CAMSV, CAMSV_FBC_IMGO_CTL1, 0, BIT(15) | BIT(11) | BIT(10) },
	{ CAMELLIA_CAMSV, CAMSV_MODULE_EN, ~BIT_U32(4), BIT(4) },
	{ CAMELLIA_CAMSV, CAMSV_DMA_EN, ~BIT_U32(0), BIT(0) },
	{ CAMELLIA_CAMSV, CAMSV_DB_CTL, ~BIT_U32(0), BIT(0) },
};

struct camellia_receiver {
	struct device *dev;
	struct clk_bulk_data *clocks;
	int num_clocks;
	struct clk_bulk_data extra[ARRAY_SIZE(additional_cam_clocks)];
	void __iomem *seninf;
	void __iomem *mipi;
	void __iomem *mipi_extra;
	void __iomem *camsv;
	void __iomem *m4u;
	void __iomem *larb;
	void __iomem *smi;
	void __iomem *mm_clocks;
	u32 saved[ARRAY_SIZE(camellia_dphy_setup)];
	u32 camsv_saved[ARRAY_SIZE(camellia_camsv_tg_setup)];
	u32 camsv_clk_saved;
	u32 cam_mux_saved[5];
	u32 before;
	u32 timestamp;
	u32 dma_saved[ARRAY_SIZE(camellia_camsv_dma_setup)];
	u32 monitor_port_saved;
	u32 monitor_con_saved;
	void *frame;
	dma_addr_t frame_dma;
	bool monitoring;
	bool diagnostics;
	bool active;
};

static DEFINE_MUTEX(receiver_lock);
static struct camellia_receiver *receiver;

static int camellia_camsv_reset(void __iomem *base)
{
	u32 status;
	int ret;

	writel(0, base + CAMSV_SW_CTL);
	writel(1, base + CAMSV_SW_CTL);
	ret = readl_poll_timeout(base + CAMSV_SW_CTL, status,
				 (status & 3) == 3, 10, 10000);
	writel(4, base + CAMSV_SW_CTL);
	writel(0, base + CAMSV_SW_CTL);

	return ret;
}

static void camellia_cam_mux_enable(struct camellia_receiver *rx)
{
	void __iomem *base = rx->seninf;
	u32 sel = 0x0400 + 4 * (cam_mux / 4);
	u32 mask = 0xf << (8 * (cam_mux % 4));
	u32 ctrl = SENINF_CAM_MUX_CTRL(cam_mux);
	u32 check = SENINF_CAM_MUX_CHK(cam_mux);

	rx->cam_mux_saved[0] = readl(base + sel);
	rx->cam_mux_saved[1] = readl(base + ctrl);
	rx->cam_mux_saved[2] = readl(base + check);
	rx->cam_mux_saved[3] = readl(base + check + 4);
	rx->cam_mux_saved[4] = readl(base + SENINF_CAM_MUX_EN);
	writel(rx->cam_mux_saved[0] & ~mask, base + sel);
	writel(0, base + check + 4);
	writel(rx->cam_mux_saved[2] & ~GENMASK(1, 0), base + check);
	writel((rx->cam_mux_saved[1] & 0xffc0e0fc) | 0x002b0003, base + ctrl);
	writel(GENMASK(1, 0) << (2 * cam_mux), base + SENINF_CAM_MUX_IRQ);
	writel(rx->cam_mux_saved[4] | BIT(cam_mux), base + SENINF_CAM_MUX_EN);
}

static void camellia_cam_mux_restore(struct camellia_receiver *rx)
{
	void __iomem *base = rx->seninf;
	u32 check = SENINF_CAM_MUX_CHK(cam_mux);

	writel(rx->cam_mux_saved[4], base + SENINF_CAM_MUX_EN);
	writel(rx->cam_mux_saved[3], base + check + 4);
	writel(rx->cam_mux_saved[2], base + check);
	writel(rx->cam_mux_saved[1], base + SENINF_CAM_MUX_CTRL(cam_mux));
	writel(rx->cam_mux_saved[0], base + 0x0400 + 4 * (cam_mux / 4));
}

static void __iomem *camellia_receiver_addr(struct camellia_receiver *rx,
					  const struct camellia_receiver_reg *reg)
{
	if (reg->block == CAMELLIA_SENINF)
		return rx->seninf + reg->offset;
	if (reg->offset >= CAMELLIA_MIPI_ANALOG_SIZE)
		return rx->mipi_extra + reg->offset - CAMELLIA_MIPI_ANALOG_SIZE;
	return rx->mipi + reg->offset;
}

int camellia_receiver_start(bool diagnostics)
{
	struct camellia_receiver *rx;
	void __iomem *dma_base;
	int ret;
	size_t i;

	mutex_lock(&receiver_lock);
	rx = receiver;
	if (!rx || rx->active) {
		ret = rx ? -EBUSY : -EPROBE_DEFER;
		goto unlock;
	}
	rx->diagnostics = diagnostics;
	rx->frame = dma_alloc_coherent(rx->dev, CAMSV_FRAME_ALLOC_SIZE,
				      &rx->frame_dma, GFP_KERNEL);
	if (!rx->frame) {
		ret = -ENOMEM;
		goto unlock;
	}
	memset(rx->frame, 0xa5, CAMSV_FRAME_ALLOC_SIZE);
	dma_wmb();

	ret = pm_runtime_resume_and_get(rx->dev);
	if (ret < 0)
		goto free_frame;
	ret = clk_bulk_prepare_enable(rx->num_clocks, rx->clocks);
	if (ret) {
		pm_runtime_put_sync_suspend(rx->dev);
		goto free_frame;
	}

	ret = clk_bulk_prepare_enable(ARRAY_SIZE(rx->extra), rx->extra);
	if (ret) {
		clk_bulk_disable_unprepare(rx->num_clocks, rx->clocks);
		pm_runtime_put_sync_suspend(rx->dev);
		goto free_frame;
	}
	dma_base = rx->camsv;
	rx->camsv_clk_saved = readl(dma_base + CAMSV_CLK_EN);
	writel(rx->camsv_clk_saved | GENMASK(2, 0) | BIT(15), dma_base + CAMSV_CLK_EN);
	ret = camellia_camsv_reset(dma_base);
	if (ret) {
		dev_err(rx->dev, "CAMSV4 failed to reset before capture\n");
		writel(rx->camsv_clk_saved, dma_base + CAMSV_CLK_EN);
		clk_bulk_disable_unprepare(ARRAY_SIZE(rx->extra), rx->extra);
		clk_bulk_disable_unprepare(rx->num_clocks, rx->clocks);
		pm_runtime_put_sync_suspend(rx->dev);
		goto free_frame;
	}
	writel(rx->camsv_clk_saved | GENMASK(2, 0) | BIT(15), dma_base + CAMSV_CLK_EN);
	for (i = 0; i < ARRAY_SIZE(camellia_dphy_setup); i++) {
		const struct camellia_receiver_reg *reg = &camellia_dphy_setup[i];
		void __iomem *addr = camellia_receiver_addr(rx, reg);

		rx->saved[i] = readl(addr);
		writel((rx->saved[i] & reg->keep) | reg->value, addr);
	}
	camellia_cam_mux_enable(rx);
	for (i = 0; i < ARRAY_SIZE(camellia_camsv_tg_setup); i++) {
		const struct camellia_receiver_reg *reg = &camellia_camsv_tg_setup[i];
		void __iomem *addr = dma_base + reg->offset;

		rx->camsv_saved[i] = readl(addr);
		writel((rx->camsv_saved[i] & reg->keep) | reg->value, addr);
	}
	rx->timestamp = readl(dma_base + CAMSV_TG_TIMESTAMP);
	if (diagnostics && !readl(rx->larb + SMI_LARB_MON_EN)) {
		rx->monitor_port_saved = readl(rx->larb + SMI_LARB_MON_PORT);
		rx->monitor_con_saved = readl(rx->larb + SMI_LARB_MON_CON);
		writel(CAMSV_LARB_PORT, rx->larb + SMI_LARB_MON_PORT);
		writel(0, rx->larb + SMI_LARB_MON_CON);
		writel(1, rx->larb + SMI_LARB_MON_CLR);
		writel(0, rx->larb + SMI_LARB_MON_CLR);
		writel(1, rx->larb + SMI_LARB_MON_EN);
		rx->monitoring = true;
	}
	if (diagnostics) {
		struct iommu_domain *domain = iommu_get_domain_for_dev(rx->dev);
		phys_addr_t pa = iommu_iova_to_phys(domain, rx->frame_dma);
		phys_addr_t end_pa = iommu_iova_to_phys(domain, rx->frame_dma + CAMSV_FRAME_DATA_SIZE - 1);

		dev_info(rx->dev, "CAMSV4 DMA %pad M4U pgtable=%08x config=%08x larb13p6=%08x OSTD=%x smi=%08x gates=%08x address=%pa/%pa\n",
			 &rx->frame_dma,
			 readl(rx->m4u), readl(rx->m4u + 0x110),
			 readl(rx->larb + SMI_LARB_NONSEC(CAMSV_LARB_PORT)),
			 readl(rx->larb + SMI_LARB_OSTD(CAMSV_LARB_PORT)),
			 readl(rx->smi + SMI_BUS_SEL), readl(rx->mm_clocks + 0x100), &pa, &end_pa);
	}
	for (i = 0; !timing_only && i < ARRAY_SIZE(camellia_camsv_dma_setup); i++) {
		const struct camellia_receiver_reg *reg = &camellia_camsv_dma_setup[i];
		u32 value = reg->value;

		if (reg->offset == CAMSV_DMA_BASE)
			value = lower_32_bits(rx->frame_dma);
		if (reg->offset == CAMSV_FRAME_HEADER)
			value = lower_32_bits(rx->frame_dma + CAMSV_FRAME_HEADER_OFFSET);

		rx->dma_saved[i] = readl(dma_base + reg->offset);
		writel((rx->dma_saved[i] & reg->keep) | value, dma_base + reg->offset);
	}
	writel(readl(dma_base + CAMSV_TG_SEN_MODE) | BIT(0),
	       dma_base + CAMSV_TG_SEN_MODE);
	writel(readl(dma_base + CAMSV_TG_VF_CON) | BIT(0),
	       dma_base + CAMSV_TG_VF_CON);
	rx->before = readl(rx->seninf + SENINF3_CSI2_PACKET_COUNT);
	rx->active = true;
	fsleep(1000);
	goto unlock;

free_frame:
	dma_free_coherent(rx->dev, CAMSV_FRAME_ALLOC_SIZE, rx->frame, rx->frame_dma);
	rx->frame = NULL;
unlock:
	mutex_unlock(&receiver_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(camellia_receiver_start);

int camellia_receiver_wait(void)
{
	struct camellia_receiver *rx;
	u32 count, errors;
	const u8 *last_row;
	int ret = -ENODEV;

	mutex_lock(&receiver_lock);
	rx = receiver;
	if (rx && rx->active) {
		last_row = rx->frame + (CAMSV_FRAME_HEIGHT - 1) * CAMSV_FRAME_STRIDE;
		/* Wait for both the controller and the last DMA row. */
		ret = read_poll_timeout(readl, count,
				((errors = readl(rx->camsv + CAMSV_IRQ_STATUS) & CAMSV_IRQ_DMA_ERROR) ||
				 ((count & CAMSV_FBC_WRITE_COUNT) &&
				  memchr_inv(last_row, 0xa5, CAMSV_FRAME_LINE_BYTES))),
				2000, 800000, false, rx->camsv + CAMSV_FBC_IMGO_CTL2);
		if (!ret && errors)
			ret = -EIO;
	}
	mutex_unlock(&receiver_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(camellia_receiver_wait);

static int camellia_receiver_shutdown(struct camellia_receiver *rx, void *frame)
{
	void __iomem *dma_base = rx->camsv;
	u32 irq = readl(dma_base + CAMSV_IRQ_STATUS);
	u32 dma_enable = readl(dma_base + CAMSV_DMA_EN);
	u32 dma_base_addr = readl(dma_base + CAMSV_DMA_BASE);
	u32 dma_status = readl(dma_base + 0x400);
	u32 dma_addr_other = readl(dma_base + 0x424);
	u32 fbc1 = readl(dma_base + CAMSV_FBC_IMGO_CTL1);
	u32 fbc2 = readl(dma_base + CAMSV_FBC_IMGO_CTL2);
	u32 active_address = readl(dma_base + 0x450);
	u32 dma_error = readl(dma_base + 0x44c);
	int ret;
	size_t i, lines = 0;
	bool guard;

	if (rx->diagnostics)
		dev_info(rx->dev, "CAMSV4 time %08x -> %08x state=%08x irq=%08x timing_only=%u\n",
			 rx->timestamp, readl(dma_base + CAMSV_TG_TIMESTAMP),
			 readl(dma_base + CAMSV_TG_STATE), irq, timing_only);
	writel(readl(dma_base + CAMSV_TG_VF_CON) & ~BIT_U32(0),
	       dma_base + CAMSV_TG_VF_CON);
	ret = camellia_camsv_reset(dma_base);
	if (ret)
		dev_err(rx->dev, "CAMSV4 DMA reset acknowledgment timed out\n");

	i = timing_only ? 0 : ARRAY_SIZE(camellia_camsv_dma_setup);
	while (i--) {
		const struct camellia_receiver_reg *reg = &camellia_camsv_dma_setup[i];

		writel(rx->dma_saved[i], dma_base + reg->offset);
	}

	if (rx->diagnostics)
		dev_info(rx->dev, "SENINF3 packets %08x -> %08x, irq %08x, mux size %08x, cam mux %u size %08x IRQ %08x\n",
			 rx->before, readl(rx->seninf + SENINF3_CSI2_PACKET_COUNT),
			 readl(rx->seninf + SENINF3_CSI2_IRQ_STATUS),
			 readl(rx->seninf + SENINF_MUX0_SIZE),
			 cam_mux, readl(rx->seninf + SENINF_CAM_MUX_CHK(cam_mux) + 8),
			 readl(rx->seninf + SENINF_CAM_MUX_IRQ));
	i = ARRAY_SIZE(camellia_camsv_tg_setup);
	while (i--) {
		const struct camellia_receiver_reg *reg = &camellia_camsv_tg_setup[i];

		writel(rx->camsv_saved[i], dma_base + reg->offset);
	}
	camellia_cam_mux_restore(rx);
	i = ARRAY_SIZE(camellia_dphy_setup);
	while (i--) {
		const struct camellia_receiver_reg *reg = &camellia_dphy_setup[i];

		writel(rx->saved[i], camellia_receiver_addr(rx, reg));
	}
	if (rx->monitoring) {
		writel(0, rx->larb + SMI_LARB_MON_EN);
		dev_info(rx->dev, "CAMSV4 LARB13 port 6 bus requests=%u beats=%u bytes=%u\n",
			 readl(rx->larb + SMI_LARB_MON_REQ_CNT),
			 readl(rx->larb + SMI_LARB_MON_BEAT_CNT),
			 readl(rx->larb + SMI_LARB_MON_BYTE_CNT));
		writel(rx->monitor_port_saved, rx->larb + SMI_LARB_MON_PORT);
		writel(rx->monitor_con_saved, rx->larb + SMI_LARB_MON_CON);
		rx->monitoring = false;
	}
	writel(rx->camsv_clk_saved, dma_base + CAMSV_CLK_EN);
	clk_bulk_disable_unprepare(ARRAY_SIZE(rx->extra), rx->extra);
	clk_bulk_disable_unprepare(rx->num_clocks, rx->clocks);
	pm_runtime_put_sync_suspend(rx->dev);

	dma_rmb();
	for (i = 0; i < CAMSV_FRAME_HEIGHT; i++) {
		if (memchr_inv(rx->frame + i * CAMSV_FRAME_STRIDE, 0xa5, CAMSV_FRAME_STRIDE))
			lines++;
	}
	guard = !memchr_inv(rx->frame + CAMSV_FRAME_HEADER_OFFSET + SZ_4K, 0xa5,
			    SZ_64K - SZ_4K);
	if (rx->diagnostics || !guard || lines != CAMSV_FRAME_HEIGHT) {
		dev_info(rx->dev, "CAMSV4 DMA regs base=%08x next=%08x enable=%08x status=%08x\n",
			 dma_base_addr, dma_addr_other, dma_enable, dma_status);
		dev_info(rx->dev, "CAMSV4 FBC=%08x/%08x DMA status at 0x44c=%08x 0x450=%08x\n",
			 fbc1, fbc2, dma_error, active_address);
		dev_info(rx->dev, "CAMSV4 DMA irq=%08x, rows updated=%zu/%u, guard intact=%u\n",
			 irq, lines, CAMSV_FRAME_HEIGHT, guard);
	}
	if (frame && !ret) {
		if (guard && lines == CAMSV_FRAME_HEIGHT)
			memcpy(frame, rx->frame, CAMELLIA_RAW_SIZE);
		else
			ret = -EIO;
	}
	dma_free_coherent(rx->dev, CAMSV_FRAME_ALLOC_SIZE, rx->frame, rx->frame_dma);
	rx->frame = NULL;
	rx->active = false;
	return ret;
}

int camellia_receiver_finish(void *frame)
{
	int ret = -ENODEV;

	mutex_lock(&receiver_lock);
	if (receiver && receiver->active)
		ret = camellia_receiver_shutdown(receiver, frame);
	mutex_unlock(&receiver_lock);
	return ret;
}
EXPORT_SYMBOL_GPL(camellia_receiver_finish);

void camellia_receiver_stop(void)
{
	camellia_receiver_finish(NULL);
}
EXPORT_SYMBOL_GPL(camellia_receiver_stop);

static void camellia_put_clock(void *data)
{
	clk_put(data);
}

static int camellia_get_extra_clocks(struct camellia_receiver *rx)
{
	struct of_phandle_args args;
	int ret;
	size_t i;

	ret = of_parse_phandle_with_args(rx->dev->of_node, "clocks", "#clock-cells", 0, &args);
	if (ret)
		return ret;

	for (i = 0; i < ARRAY_SIZE(rx->extra); i++) {
		args.args[0] = additional_cam_clocks[i];
		rx->extra[i].clk = of_clk_get_from_provider(&args);
		if (IS_ERR(rx->extra[i].clk)) {
			ret = PTR_ERR(rx->extra[i].clk);
			break;
		}
		ret = devm_add_action_or_reset(rx->dev, camellia_put_clock, rx->extra[i].clk);
		if (ret)
			break;
	}
	of_node_put(args.np);
	return ret;
}

static int camellia_receiver_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct camellia_receiver *rx;
	struct resource *mipi, *seninf, *camsv;
	void __iomem *camsv_base;
	size_t i;
	int ret;

	rx = devm_kzalloc(dev, sizeof(*rx), GFP_KERNEL);
	if (!rx)
		return -ENOMEM;
	rx->dev = dev;
	if (dma_bits < 30 || dma_bits > 32)
		return dev_err_probe(dev, -EINVAL, "DMA address width must be 30 to 32 bits\n");
	if (cam_mux < 3 || cam_mux > 8)
		return dev_err_probe(dev, -EINVAL, "camera mux must be between 3 and 8\n");
	seninf = platform_get_resource_byname(pdev, IORESOURCE_MEM, "seninf");
	rx->seninf = devm_ioremap_resource(dev, seninf);
	if (IS_ERR(rx->seninf))
		return PTR_ERR(rx->seninf);
	camsv = platform_get_resource_byname(pdev, IORESOURCE_MEM, "camsv");
	if (!camsv || resource_size(camsv) < CAMSV_CAPTURE_OFFSET + CAMSV_STRIDE)
		return dev_err_probe(dev, -EINVAL, "CAMSV4 lies outside the camera MMIO resource\n");
	camsv_base = devm_ioremap_resource(dev, camsv);
	if (IS_ERR(camsv_base))
		return PTR_ERR(camsv_base);
	rx->camsv = camsv_base + CAMSV_CAPTURE_OFFSET;
	mipi = platform_get_resource_byname(pdev, IORESOURCE_MEM, "mipi-rx");
	rx->mipi = devm_ioremap_resource(dev, mipi);
	if (IS_ERR(rx->mipi))
		return PTR_ERR(rx->mipi);
	if (resource_size(mipi) >= CAMELLIA_MIPI_SIZE) {
		rx->mipi_extra = rx->mipi + CAMELLIA_MIPI_ANALOG_SIZE;
	} else {
		/* The initial diagnostic DT includes only the analog PHY banks. */
		if (resource_size(mipi) != CAMELLIA_MIPI_ANALOG_SIZE ||
		    !devm_request_mem_region(dev, mipi->end + 1, CAMELLIA_MIPI_SIZE - CAMELLIA_MIPI_ANALOG_SIZE, "mipi-rx-dphy"))
			return -EBUSY;
		rx->mipi_extra = devm_ioremap(dev, mipi->end + 1, CAMELLIA_MIPI_SIZE - CAMELLIA_MIPI_ANALOG_SIZE);
		if (!rx->mipi_extra)
			return -ENOMEM;
	}
	for (i = 0; i < ARRAY_SIZE(camellia_dphy_setup); i++) {
		const struct camellia_receiver_reg *reg = &camellia_dphy_setup[i];
		resource_size_t size = reg->block == CAMELLIA_SENINF ?
				       resource_size(seninf) : CAMELLIA_MIPI_SIZE;

		if (reg->offset % sizeof(u32) || reg->offset + sizeof(u32) > size)
			return dev_err_probe(dev, -EINVAL, "receiver register %#x outside MMIO\n",
					     reg->offset);
	}
	rx->num_clocks = devm_clk_bulk_get_all(dev, &rx->clocks);
	if (rx->num_clocks <= 0)
		return dev_err_probe(dev, rx->num_clocks ?: -ENODEV,
				     "receiver clocks unavailable\n");
	ret = camellia_get_extra_clocks(rx);
	if (ret)
		return dev_err_probe(dev, ret, "CAMSV clocks unavailable\n");
	if (!device_iommu_mapped(dev))
		return dev_err_probe(dev, -ENODEV, "CAMSV4 IOMMU domain unavailable\n");
	rx->m4u = devm_ioremap(dev, 0x14016000, SZ_4K);
	rx->larb = devm_ioremap(dev, 0x1a001000, SZ_4K);
	rx->smi = devm_ioremap(dev, 0x14002000, SZ_4K);
	rx->mm_clocks = devm_ioremap(dev, 0x14000000, SZ_4K);
	if (!rx->m4u || !rx->larb || !rx->smi || !rx->mm_clocks)
		return -ENOMEM;
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(dma_bits));
	if (ret)
		return dev_err_probe(dev, ret, "CAMSV %u-bit DMA unavailable\n", dma_bits);
	ret = devm_pm_runtime_enable(dev);
	if (ret)
		return ret;
	mutex_lock(&receiver_lock);
	if (receiver)
		ret = -EBUSY;
	else
		receiver = rx;
	mutex_unlock(&receiver_lock);
	return ret;
}

static void camellia_receiver_remove(struct platform_device *pdev)
{
	mutex_lock(&receiver_lock);
	if (receiver && receiver->dev == &pdev->dev) {
		if (receiver->active)
			camellia_receiver_shutdown(receiver, NULL);
		receiver = NULL;
	}
	mutex_unlock(&receiver_lock);
}

static const struct of_device_id camellia_receiver_match[] = {
	{ .compatible = "xiaomi,camellia-camera-receiver-probe" },
	{ }
};

static struct platform_driver camellia_receiver_driver = {
	.probe = camellia_receiver_probe,
	.remove = camellia_receiver_remove,
	.driver = {
		.name = "camellia-receiver-probe",
		.of_match_table = camellia_receiver_match,
	},
};
module_platform_driver(camellia_receiver_driver);

MODULE_DESCRIPTION("Camellia OV48B SENINF receiver diagnostic");
MODULE_LICENSE("GPL");
