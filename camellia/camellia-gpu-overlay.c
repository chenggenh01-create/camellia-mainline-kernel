// SPDX-License-Identifier: GPL-2.0-only
#include <linux/module.h>
#include <linux/of.h>

#include "gpu-dtbo.h"

static int __init camellia_gpu_overlay_init(void)
{
	int id = 0;
	int ret;

	ret = of_overlay_fdt_apply(gpu_dtbo, sizeof(gpu_dtbo), &id, NULL);
	if (ret) {
		if (id)
			of_overlay_remove(&id);
		return ret;
	}

	pr_info("Camellia GPU device-tree overlay applied\n");
	return 0;
}
module_init(camellia_gpu_overlay_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Camellia GPU runtime device-tree overlay");
