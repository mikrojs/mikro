#pragma once

#include "mikrojs/device_store.h"

extern const MIKDeviceStore mik__rp2_device_store;

/* Register every stored env var, secrets included, with the runtime via
 * MIK_SetEnvVar(). */
void mik__rp2_load_env(MIKRuntime* mik_rt);

/* Apply MIK_LOG_LEVEL from the stored env to the log hook; an unknown value
 * leaves the level as it is. */
void mik__rp2_apply_log_level(void);
