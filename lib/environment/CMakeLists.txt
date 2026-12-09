# SPDX-FileCopyrightText: Copyright 2026 ID8 Engineering AB
# SPDX-License-Identifier: Apache-2.0

zephyr_library()
zephyr_library_sources_ifdef(CONFIG_ENVIRONMENT_FAKE environment_fake.c)
zephyr_library_sources_ifdef(CONFIG_ENVIRONMENT_HTS221 environment_hts221.c)
