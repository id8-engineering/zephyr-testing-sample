# SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources_ifdef(CONFIG_TELEMETRY_PUBLISHER_LOG publisher_log.c)
zephyr_library_sources_ifdef(CONFIG_TELEMETRY_PUBLISHER_MQTT publisher_mqtt.c)
