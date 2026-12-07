/*
 * Kernel interface of the stock B6 e-ink driver (4.19.191, MediaTek "mtk_disp_mgr" + legacy ION).
 * Recovered from disassembly; see docs/eink-driver.md "Update interface". Only the update ioctl is
 * used: the kernel loads the waveform, sets VCOM and powers the panel itself.
 */
#ifndef EINK_HW_H
#define EINK_HW_H
#include <stddef.h>
#include <stdint.h>

#define PANEL_W 1448            /* driver layer, landscape; image (0,0) = physical top-right */
#define PANEL_H 1072

struct ion_allocation_data {    /* legacy ION, 4.19 MTK */
	uint64_t len;
	uint64_t align;
	uint32_t heap_id_mask;
	uint32_t flags;
	int32_t handle;
	uint32_t pad;
};
struct ion_fd_data { int32_t handle; int32_t fd; };
struct ion_handle_data { int32_t handle; };

#define ION_IOC_ALLOC 0xc0204900u
#define ION_IOC_FREE  0xc0044901u
#define ION_IOC_SHARE 0xc0084904u
#define ION_HEAP_MASK 0x400u    /* as libminiui */
#define ION_FLAGS     3u

struct eink_update_config {
	uint32_t mode;
	uint32_t x0, y0, x1, y1;       /* inclusive, layer coordinates */
	uint32_t dither;
	uint32_t zero24;
	uint32_t saturation, contrast, brightness;   /* RGB layers only; kernel global wins if != 0 */
	int32_t fd;                    /* dma-buf */
	uint32_t format;               /* 1 = Y8 */
	uint32_t layer_x, layer_y;
	uint32_t layer_w, layer_h;
	uint32_t one;
};
_Static_assert(sizeof(struct ion_allocation_data) == 32, "ion_allocation_data");
_Static_assert(sizeof(struct eink_update_config) == 68, "eink_update_config");
_Static_assert(offsetof(struct eink_update_config, fd) == 40, "fd offset");
_Static_assert(offsetof(struct eink_update_config, layer_w) == 56, "layer_w offset");

#define DISP_IOCTL_EINK_UPDATE 0x40444fe4u  /* _IOW('O', 0xe4, 68) */

#endif
