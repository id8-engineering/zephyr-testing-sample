# SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(publisher_mqtt_test)
target_sources(app PRIVATE src/test_publisher_mqtt.c)

# The test includes publisher_mqtt.c directly to reach its static state, and
# uses publishing.h, which is private to the telemetry_app library.
target_include_directories(app PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/publisher
  ${CMAKE_CURRENT_SOURCE_DIR}/../../../lib/telemetry_app
)

# The test builds publisher_mqtt.c itself instead of enabling
# CONFIG_TELEMETRY_PUBLISHER_MQTT, since that would also link the real MQTT
# library. Its Kconfig options are therefore set here.
target_compile_definitions(app PRIVATE
  CONFIG_TELEMETRY_MQTT_BROKER_ADDR="127.0.0.1"
  CONFIG_TELEMETRY_MQTT_BROKER_PORT=1883
  CONFIG_TELEMETRY_MQTT_TOPIC="zts/telemetry"
  CONFIG_TELEMETRY_MQTT_CLIENT_ID="zts-test"
  CONFIG_TELEMETRY_MQTT_RECONNECT_DELAY_MS=5000
  CONFIG_TELEMETRY_MQTT_ACK_TIMEOUT_MS=2000
  CONFIG_TELEMETRY_MQTT_BUFFER_SIZE=256
)
