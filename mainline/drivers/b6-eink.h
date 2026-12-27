/* SPDX-License-Identifier: GPL-2.0-only */
/* Bigme B6 e-ink: interfaces between panel-b6-eink, b6-epd-pmic and the e-ink engine (mtk_eink.c) */
#ifndef _LINUX_B6_EINK_H
#define _LINUX_B6_EINK_H

#include <linux/types.h>

struct drm_display_mode;

/* panel-b6-eink.c: hardware timing (432 x 1089) from the DT; logical mode derived from it */
int b6_eink_panel_hw_mode(struct drm_display_mode *m);
void b6_eink_panel_logical_mode(const struct drm_display_mode *hw, struct drm_display_mode *m);

/* b6-epd-pmic.c: panel temperature (any build); power only with CONFIG_B6_EPD_PMIC_POWER */
int b6_epd_temperature(int *temp);
int b6_epd_ready(void);			/* 0 = this reader's VCOM is confirmed */
int b6_epd_power_on(u32 window_ms, int *temp);
void b6_epd_power_off(void);
int b6_epd_power_extend(u32 window_ms);	/* E4: rails stay on, new window from now */
u32 b6_epd_status(void);
u32 b6_epd_rails(void);			/* last power off / extend: bit 0 fault, PG, INT1, INT2 */

#endif
