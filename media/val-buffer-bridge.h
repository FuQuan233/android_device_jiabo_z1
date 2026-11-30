/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MT6572_VAL_BUFFER_BRIDGE_H
#define MT6572_VAL_BUFFER_BRIDGE_H
#include <stdint.h>
#include <stddef.h>
int mt6572_bridge_fd(void);
int mt6572_bridge_buffer(uintptr_t va, size_t bytes, uint32_t *id,
			 uint32_t *offset, int require_coherent);
int mt6572_bridge_sync(int cpu);
int mt6572_bridge_set_engine(int encoder);
int mt6572_bridge_power(int enable);
#endif
