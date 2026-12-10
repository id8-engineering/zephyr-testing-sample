/*
 * SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stddef.h>

#include <zephyr/device.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/logging/log.h>

#include <app/lib/environment.h>

LOG_MODULE_REGISTER(environment_hts221, LOG_LEVEL_INF);

/* The HTS221 described in devicetree. */
static const struct device *const hts221 = DEVICE_DT_GET_ONE(st_hts221);

/**
 * @brief Check at startup that the HTS221 is ready.
 */
static int environment_hts221_init(void)
{
	if (!device_is_ready(hts221)) {
		LOG_ERR("HTS221 %s is not ready", hts221->name);
		return -ENODEV;
	}

	LOG_INF("HTS221 %s is ready", hts221->name);

	return 0;
}

SYS_INIT(environment_hts221_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

int environment_read(struct environment_reading *dst)
{
	struct sensor_value temperature;
	struct sensor_value humidity;

	if (dst == NULL) {
		return -EINVAL;
	}

	if (!device_is_ready(hts221)) {
		return -ENODEV;
	}

	int err = sensor_sample_fetch(hts221);
	if (err < 0) {
		LOG_ERR("Failed to fetch sample (%d)", err);
		return err;
	}

	err = sensor_channel_get(hts221, SENSOR_CHAN_AMBIENT_TEMP, &temperature);
	if (err < 0) {
		LOG_ERR("Failed to get temperature (%d)", err);
		return err;
	}

	err = sensor_channel_get(hts221, SENSOR_CHAN_HUMIDITY, &humidity);
	if (err < 0) {
		LOG_ERR("Failed to get humidity (%d)", err);
		return err;
	}

	dst->temperature_mc = (int32_t)sensor_value_to_milli(&temperature);
	dst->humidity_mpct = (uint32_t)sensor_value_to_milli(&humidity);

	return 0;
}
