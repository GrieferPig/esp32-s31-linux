/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef ESP32_OVERLAY_PLATFORM_H
#define ESP32_OVERLAY_PLATFORM_H

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ESP32_OVERLAY_PROFILE "/usr/lib/esp32-overlays/platform"
#define ESP32_OVERLAY_DIR "/usr/lib/esp32-overlays"

static inline const char *esp_overlay_path(const char *key, const char *default_path)
{
	const char *path = getenv(key);

	return path && *path ? path : default_path;
}

static inline const char *esp_overlay_root_path(const char *key,
						const char *default_path,
						char *buf, size_t size)
{
	const char *path = getenv(key);
	const char *root;

	if (path && *path)
		return path;
	root = getenv("ESP32_CONFIG_ROOT");
	if (root && *root) {
		int n = snprintf(buf, size, "%s%s", root, default_path);

		if (n > 0 && (size_t)n < size)
			return buf;
	}
	return default_path;
}

/* Open precisely the board-selected interface. An absent or incompatible
 * driver is not a reason to try a different device.
 */
static inline int esp_overlay_open(int flags)
{
	char profile_buf[PATH_MAX];
	const char *profile = esp_overlay_root_path("ESP32_OVERLAY_PLATFORM",
						    ESP32_OVERLAY_PROFILE,
						    profile_buf, sizeof(profile_buf));
	char line[PATH_MAX], path[PATH_MAX], extra;
	FILE *file = fopen(profile, "r");

	if (!file)
		return -1;
	while (fgets(line, sizeof(line), file)) {
		if (sscanf(line, "device %4095s %c", path, &extra) == 1) {
			fclose(file);
			if (strncmp(path, "/dev/", 5)) {
				errno = EINVAL;
				return -1;
			}
			return open(path, flags | O_CLOEXEC);
		}
	}
	fclose(file);
	errno = ENODEV;
	return -1;
}

#endif
