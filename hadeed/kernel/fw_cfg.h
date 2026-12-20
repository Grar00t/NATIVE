/* Copyright (c) 2026 Sulaiman Alshammari. MIT. */
#ifndef HADEED_KERNEL_FW_CFG_H
#define HADEED_KERNEL_FW_CFG_H

#include <stdbool.h>

/*
 * True when running under a hypervisor that exposes the QEMU firmware
 * configuration device and it holds a file with this exact name (for
 * example one given by -fw_cfg name=opt/hadeed/net-test,string=1). On bare
 * hardware the CPUID hypervisor bit is clear and no port is touched.
 */
bool fw_cfg_has_file(const char *name);

#endif /* HADEED_KERNEL_FW_CFG_H */
