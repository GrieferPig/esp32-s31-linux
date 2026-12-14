// SPDX-License-Identifier: GPL-2.0-only
#ifndef ESP32_CONFIG_SETTINGS_H
#define ESP32_CONFIG_SETTINGS_H
#include <stdbool.h>
#include <sys/types.h>
const char *config_root(void);
const char *config_run(void);
bool config_persist(const char *root);
int config_mkdir(const char *path, mode_t mode);
int config_save(const char *path, mode_t mode, const char *format, ...)
	__attribute__((format(printf, 3, 4)));
char *config_read(const char *path, size_t max);
char *config_path(const char *base, const char *path);
int config_error(const char *message);
int config_exec(char *const args[]);
int config_settings(const char *name, int argc, char **argv);
int config_service(const char *service, const char *action);
int config_wifi(int argc, char **argv);
int config_wifi_scan(void);
bool config_usb_feature(const char *key);
int config_usb(int argc, char **argv);
int config_soc(void);
bool config_perf_status(bool *saved, bool *live);
int config_perf(int argc, char **argv);
int config_dispatch(int argc, char **argv);
int config_menu(const char *section);
#endif
