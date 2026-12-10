/*
 * SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stddef.h>

#include <zephyr/init.h>
#include <zephyr/logging/log.h>

#include <app/lib/environment.h>

LOG_MODULE_REGISTER(environment_fake, LOG_LEVEL_INF);

/**
 * @brief Warn at startup that the readings are not from a sensor.
 *
 * The fake environment is the default when no HTS221 is in devicetree, so the
 * warning makes a missing sensor visible in the console.
 */
static int environment_fake_init(void)
{
	LOG_WRN("Using fake environment, readings are not from a sensor");

	return 0;
}

SYS_INIT(environment_fake_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

int environment_read(struct environment_reading *dst)
{
	if (dst == NULL) {
		return -EINVAL;
	}

	dst->temperature_mc = CONFIG_ENVIRONMENT_FAKE_TEMPERATURE_MC;
	dst->humidity_mpct = CONFIG_ENVIRONMENT_FAKE_HUMIDITY_MPCT;

	return 0;
}
