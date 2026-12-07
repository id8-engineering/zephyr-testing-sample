# SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
# SPDX-License-Identifier: Apache-2.0

if(CONFIG_TELEMETRY_PUBLISHER_LOG OR CONFIG_TELEMETRY_PUBLISHER_MQTT)
  add_subdirectory(publisher)
endif()
add_subdirectory_ifdef(CONFIG_ENVIRONMENT_FAKE environment)
add_subdirectory_ifdef(CONFIG_TELEMETRY telemetry)
add_subdirectory_ifdef(CONFIG_TELEMETRY_QUEUE telemetry_queue)
add_subdirectory_ifdef(CONFIG_TELEMETRY_APP telemetry_app)
