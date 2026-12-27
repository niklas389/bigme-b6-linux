/* SPDX-License-Identifier: GPL-2.0-only */
/* b6-cpufreq's interface for the voltage tracking driver (b6-eem.c) */
#ifndef B6_CPUFREQ_H
#define B6_CPUFREQ_H

#include <linux/types.h>

#define B6CF_EEM_NR_OPP		16
#define B6CF_EEM_STEP_UV(s)	(518750 + 6250 * (s))	/* MT6357 VPROC step -> uV */

bool b6cf_started(void);
int b6cf_check_bin(void);		/* 0 = the tables belong to this chip's speed bin */
/* cluster 0 = L (cpu0-3), 1 = LL (cpu4-7); OPP 0 = fastest */
unsigned int b6cf_signoff_step(unsigned int cluster, unsigned int opp);
unsigned int b6cf_opp_mhz(unsigned int cluster, unsigned int opp);
/* new VPROC steps for one cluster, checked; live when the SSPM DVFS runs, else taken at its start */
int b6cf_update_volt(unsigned int cluster, const u8 *steps);

#endif
