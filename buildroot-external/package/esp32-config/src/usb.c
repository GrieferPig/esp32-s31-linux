// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include "settings.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/esp32s31-overlay.h>
#include "esp32-overlay-platform.h"
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

int esp32_overlay_main(int argc, char **argv);

static const char *env(const char *key, const char *fallback)
{
	const char *value = getenv(key);
	return value ? value : fallback;
}

static bool chars(const char *s, const char *extra, size_t cap)
{
	if (!*s || strlen(s) > cap || !strcmp(s, ".") || !strcmp(s, ".."))
		return false;
	for (; *s; s++)
		if (!strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789", *s) &&
		    !strchr(extra, *s))
			return false;
	return true;
}

static char *value(const char *dir, const char *key)
{
	char *path = config_path(dir, key), *text = config_read(path, 4096);

	free(path);
	if (text)
		text[strcspn(text, "\r\n")] = '\0';
	return text;
}

static bool usb_mode(const char *mode)
{
	return !strcmp(mode, "host") || !strcmp(mode, "serial") || !strcmp(mode, "network");
}

bool config_usb_feature(const char *key)
{
	char *path = config_path(config_root(), "/usr/share/esp32-config/kernel-features");
	char *text = config_read(env("ESP32_CONFIG_FEATURES_FILE", path), 8192), *save;
	bool enabled = false;

	for (char *row = text ? strtok_r(text, "\r\n", &save) : NULL; row;
	     row = strtok_r(NULL, "\r\n", &save))
		if (!strncmp(row, key, strlen(key)) && !strcmp(row + strlen(key), "=1")) {
			enabled = true;
			break;
		}
	free(path); free(text);
	return enabled;
}

static int usb_parse(const char *path, char mode[8], char serial[33])
{
	char *data = config_read(path, 4096), *save;

	strcpy(mode, "host");
	strcpy(serial, "esp32-s31");
	if (!data)
		return access(path, F_OK) == 0 || errno != ENOENT;
	for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char *dst, *v;
		size_t cap, n;

		line += strspn(line, " \t");
		if (!strncmp(line, "MODE=", 5)) {
			dst = mode; v = line + 5; cap = 8;
		} else if (!strncmp(line, "SERIAL=", 7)) {
			dst = serial; v = line + 7; cap = 33;
		} else if (*line && *line != '#') {
			free(data); return 1;
		} else
			continue;
		n = strlen(v);
		while (n && isspace((unsigned char)v[n - 1]))
			v[--n] = '\0';
		if (n >= 2 && (*v == '"' || *v == '\'') && *v == v[n - 1]) {
			v[n - 1] = '\0'; v++; n -= 2;
		}
		if (n >= cap) {
			free(data); return 1;
		}
		strcpy(dst, v);
	}
	free(data);
	return !usb_mode(mode) || !chars(serial, "-", 32);
}

static bool usb_storage(const char *dev)
{
	const char *name = strrchr(dev, '/');
	char *path, *actual;
	bool usb = false;

	name = name ? name + 1 : dev;
	if (!chars(name, "_-.", 128))
		return false;
	if (asprintf(&path, "%s/class/block/%s", env("ESP32_CONFIG_SYS_DIR", "/sys"), name) < 0)
		return true;
	actual = realpath(path, NULL);
	if (actual)
		for (char *p = actual; (p = strstr(p, "/usb")); p += 4)
			if (isdigit((unsigned char)p[4])) {
				usb = true;
				break;
			}
	free(actual); free(path);
	return usb || (!strncmp(name, "sd", 2) && name[2] >= 'a' && name[2] <= 'z');
}

static bool usb_busy(void)
{
	const char *proc = env("ESP32_CONFIG_PROC_DIR", "/proc");

	for (unsigned i = 0; i < 2; i++) {
		char *path = config_path(proc, i ? "/swaps" : "/mounts");
		FILE *fp = path ? fopen(path, "r") : NULL;
		char *line = NULL;
		size_t cap = 0;
		bool busy = false;

		free(path);
		if (!fp) {
			config_error("Cannot verify USB mounts or swaps; refusing role switch.");
			return true;
		}
		while (getline(&line, &cap, fp) >= 0) {
			line[strcspn(line, " \t\r\n")] = '\0';
			if (usb_storage(line)) {
				fprintf(stderr, i ? "%s is active USB swap; disable it before switching roles.\n" :
					"USB storage %s is mounted; unmount it before switching roles.\n", line);
				busy = true;
				break;
			}
		}
		busy |= ferror(fp) != 0;
		fclose(fp); free(line);
		if (busy)
			return true;
	}
	return false;
}

static int overlay_active(void)
{
	struct s31_overlay_list list = {0};
	int fd = esp_overlay_open(O_RDONLY);
	int ret;

	if (fd < 0)
		return errno == ENOENT ? 0 : -1;
	ret = ioctl(fd, S31_OVERLAY_IOC_LIST, &list);
	close(fd);
	if (ret < 0 || list.count > sizeof(list.items)/sizeof(list.items[0]))
		return -1;
	for (unsigned i = 0; i < list.count; i++)
		if (!strncmp(list.items[i].name, "usb-device", sizeof(list.items[i].name)))
			return 1;
	return 0;
}

static int overlay_set(bool apply)
{
	char *args[] = {"esp32-config overlay", apply ? "apply" : "remove", "usb-device", "--volatile", NULL};
	return esp32_overlay_main(4, args);
}

static int attr(const char *base, const char *name, const char *data)
{
	char *path = config_path(base, name);
	int fd = path ? open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
	size_t n = strlen(data);
	ssize_t count = fd >= 0 ? write(fd, data, n) : -1;
	int ret = fd < 0 || close(fd) || count < 0 || (size_t)count != n;

	if (ret)
		perror(path ? path : "USB attribute");
	free(path);
	return ret;
}

static int marker(const char *name, const char *text)
{
	char *path = config_path(config_run(), name);
	int ret = config_save(path, 0600, "%s\n", text) != 0;

	free(path);
	return ret;
}

static char *network_path(void)
{
	const char *p = getenv("ESP32_CONFIG_NETWORK_CONF");
	char *dir, *end, *out;

	if (!p)
		return config_path(config_root(), "/persist/etc/network/interfaces.d/usb");
	dir = strdup(p);
	if (!dir)
		return NULL;
	end = strrchr(dir, '/');
	if (end)
		*end = '\0';
	out = end ? config_path(dir, "/usb") : NULL;
	free(dir);
	return out;
}

static int usb_iface(const char *name, bool start)
{
	char *conf = network_path();
	char *args[] = {start ? "ifup" : "ifdown", "-i", conf, (char *)name, NULL};
	int ret = conf ? config_exec(args) : 1;
	free(conf);
	return ret;
}

static int device_stop(const char *gadget)
{
	static const char *const nodes[] = {
		"/configs/c.1/acm.usb0", "/configs/c.1/ecm.usb0",
		"/configs/c.1/strings/0x409", "/configs/c.1", "/functions/acm.usb0",
		"/functions/ecm.usb0", "/strings/0x409", "",
	};
	static const char *const saved[] = {"/usb.mode", "/usb.network", "/usb.serial"};
	char *udc, *net;
	int ret = 1;

	if (access(gadget, F_OK)) {
		if (errno != ENOENT)
			return 1;
		goto clear;
	}
	udc = value(gadget, "/UDC");
	net = value(config_run(), "/usb.network");
	if (net) {
		char *p;
		bool failed;

		if (!chars(net, "_.-", 15) || asprintf(&p, "%s/class/net/%s", env("ESP32_CONFIG_SYS_DIR", "/sys"), net) < 0)
			goto out;
		failed = !access(p, F_OK) && usb_iface(net, false);
		free(p);
		if (failed)
			goto out;
	}
	if (udc && *udc && attr(gadget, "/UDC", "\n"))
		goto out;
	for (unsigned i = 0; i < sizeof(nodes)/sizeof(nodes[0]); i++) {
		char *path = config_path(gadget, nodes[i]);

		if (!path)
			goto out;
		int rc = i < 2 ? unlink(path) : rmdir(path);
		bool bad = rc && errno != ENOENT;

		if (bad)
			perror(path);
		free(path);
		if (bad)
			goto out;
	}
	ret = 0;
out:
	free(udc); free(net);
	if (ret)
		return 1;
clear:
	for (unsigned i = 0; i < sizeof(saved)/sizeof(saved[0]); i++) {
		char *path = config_path(config_run(), saved[i]);
		if (path)
			unlink(path);
		free(path);
	}
	return 0;
}

static uint32_t cksum(const char *serial)
{
	uint32_t crc = 0;
	size_t n = strlen(serial);

	for (size_t i = 0, left = n; i < n || left; i++) {
		crc ^= (uint32_t)(uint8_t)(i < n ? serial[i] : (char)left) << 24;
		for (unsigned j = 0; j < 8; j++)
			crc = (crc << 1) ^ (crc & 0x80000000 ? 0x04c11db7 : 0);
		if (i >= n)
			left >>= 8;
	}
	return ~crc;
}

static int bind_network(const char *name)
{
	char *path = network_path(), *text = NULL, *result = NULL, *save;
	size_t size;
	FILE *fp;
	int rc = 1;

	if (!path || !(text = config_read(path, 65536)) || !(fp = open_memstream(&result, &size)))
		goto out;
	for (char *row = strtok_r(text, "\n", &save); row; row = strtok_r(NULL, "\n", &save)) {
		const char *rest = !strncmp(row, "iface ", 6) ? strstr(row + 6, " inet ") : NULL;

		if (rest)
			fprintf(fp, "iface %s%s\n", name, rest);
		else
			fprintf(fp, "%s\n", row);
	}
	if (!fclose(fp) && !config_save(path, 0644, "%s", result))
		rc = marker("/usb.network", name) || usb_iface(name, true);
out:
	free(path); free(text); free(result);
	return rc;
}

static char *find_udc(void)
{
	char *path = config_path(env("ESP32_CONFIG_SYS_DIR", "/sys"), "/class/udc");
	char *name = NULL;

	for (unsigned i = 0; path && !name && i < 30; i++) {
		DIR *dir = opendir(path);
		struct dirent *ent;

		if (dir) {
			while ((ent = readdir(dir))) {
				struct stat st;

				if (!chars(ent->d_name, "_.:-", 128) || !strcmp(ent->d_name, ".") ||
				    !strcmp(ent->d_name, "..") ||
				    fstatat(dirfd(dir), ent->d_name, &st, 0) || !S_ISDIR(st.st_mode))
					continue;
				if (name) {
					free(name); free(path); closedir(dir);
					return NULL;
				}
				name = strdup(ent->d_name);
			}
			closedir(dir);
		}
		if (!name)
			usleep(100000);
	}
	free(path);
	return name;
}

static int device_create(const char *parent, const char *path, const char *mode, const char *serial)
{
	bool network = !strcmp(mode, "network");
	char *strings = NULL, *config = NULL, *func = NULL, *link = NULL, *udc = NULL, *v = NULL;
	char line[128], data[64];
	int ret = 1, active;

	if (access(parent, F_OK) && (mount("none", "/sys/kernel/config", "configfs", 0, NULL) &&
				     errno != EBUSY))
		return config_error("USB gadget ConfigFS is unavailable.");
	if (mkdir(path, 0755))
		return config_error("Could not create the managed USB gadget.");
	strings = config_path(path, "/strings/0x409");
	config = config_path(path, "/configs/c.1/strings/0x409");
	func = config_path(path, network ? "/functions/ecm.usb0" : "/functions/acm.usb0");
	link = config_path(path, network ? "/configs/c.1/ecm.usb0" : "/configs/c.1/acm.usb0");
	if (!strings || !config || !func || !link ||
	    config_mkdir(strings, 0755) || config_mkdir(config, 0755) || mkdir(func, 0755))
		goto out;
	snprintf(line, sizeof(line), "ESP32-S31 Linux %s\n", mode);
	snprintf(data, sizeof(data), "%s\n", serial);
	if (attr(path, "/idVendor", "0x1d6b\n") || attr(path, "/idProduct", "0x0104\n") ||
	    attr(path, "/bcdUSB", "0x0200\n") || attr(path, "/configs/c.1/MaxPower", "250\n") ||
	    attr(strings, "/manufacturer", "ESP32-S31\n") || attr(strings, "/product", line) ||
	    attr(strings, "/serialnumber", data) || attr(config, "/configuration", mode))
		goto out;
	if (network) {
		uint32_t crc = cksum(serial);

		snprintf(line, sizeof(line), "02:31:%02x:%02x:%02x:%02x\n",
			 crc >> 24, (crc >> 16) & 255, (crc >> 8) & 255, crc & 255);
		if (attr(func, "/dev_addr", line))
			goto out;
		line[1] = '6';
		if (attr(func, "/host_addr", line))
			goto out;
	}
	if (symlink(func, link))
		goto out;
	active = overlay_active();
	if (active < 0 || (!active && overlay_set(true)))
		goto out;
	udc = find_udc();
	if (!udc || attr(path, "/UDC", udc)) {
		config_error("No unique USB device controller became available.");
		goto out;
	}
	v = value(func, network ? "/ifname" : "/port_num");
	if (!v)
		goto out;
	if (network) {
		if (!chars(v, "_.-", 15) || bind_network(v))
			goto out;
	} else {
		if (!*v || strlen(v) > 4 || strspn(v, "0123456789") != strlen(v))
			goto out;
		snprintf(line, sizeof(line), "ttyGS%s", v);
		if (marker("/usb.serial", line))
			goto out;
	}
	ret = marker("/usb.mode", mode);
out:
	free(strings); free(config); free(func); free(link); free(udc); free(v);
	return ret;
}

int config_usb(int argc, char **argv)
{
	const char *action = argc ? argv[0] : "status";
	const char *override = getenv("ESP32_CONFIG_USB_CONF");
	const char *parent = env("ESP32_CONFIG_GADGET_DIR", "/sys/kernel/config/usb_gadget");
	char *conf = override ? strdup(override) : config_path(config_root(), "/etc/default/s31-usb");
	char *gadget = NULL, *lock = NULL, mode[8], serial[33], *v;
	int rc = 1, fd = -1, active;

	if (!conf)
		return 1;
	if ((!strcmp(action, "configure") && argc != 2) || argc > 2 ||
	    (strcmp(action, "configure") && argc > 1)) {
		rc = 2; goto out;
	}
	if (strcmp(action, "stop") && usb_parse(conf, mode, serial)) {
		config_error("Invalid USB settings."); goto out;
	}
	if (!strcmp(action, "status")) {
		v = value(config_run(), "/usb.mode");
		printf("Saved mode: %s\nCurrent mode: %s\n", mode, v ? v : "not managed");
		free(v);
		if (!strcmp(mode, "serial")) {
			v = value(config_run(), "/usb.serial");
			printf("Application serial port: %s%s\n", v ? "/dev/" : "", v ? v : "not active");
			puts("The main console uses the separate fixed USB Serial/JTAG port.");
			free(v);
		} else if (!strcmp(mode, "network")) {
			char *path = network_path(); v = config_read(path, 65536);
			if (v) fputs(v, stdout);
			puts("Configure the computer with another address on the same subnet. No DHCP server is started.");
			free(path); free(v);
		}
		rc = 0;
		goto out;
	}
	if (!strcmp(action, "configure")) {
		if (!usb_mode(argv[1])) { rc = 2; goto out; }
		rc = config_save(conf, 0644, "MODE=%s\nSERIAL=%s\n", argv[1], serial) != 0;
		if (!rc) puts("USB settings saved. Use usb apply to switch roles.");
		goto out;
	}
	if (strcmp(action, "apply") && strcmp(action, "stop")) {
		rc = 2; goto out;
	}
	if (!strcmp(action, "apply") && access(conf, F_OK)) {
		rc = errno != ENOENT; goto out;
	}
	lock = config_path(config_run(), "/usb.lock");
	gadget = config_path(parent, "/s31");
	if (!lock || !gadget || config_mkdir(config_run(), 0700))
		goto out;
	fd = open(lock, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0 || flock(fd, LOCK_EX))
		goto out;
	if (!strcmp(action, "apply") && strcmp(mode, "host")) {
		if (!config_usb_feature("usb_gadget") ||
		    !config_usb_feature(!strcmp(mode, "serial") ? "usb_acm" : "usb_ecm")) {
			config_error("This USB gadget mode is not supported.");
			goto out;
		}
		if (usb_busy())
			goto out;
	}
	if (*config_root()) {
		config_error("USB role changes require the live system.");
		goto out;
	}
	if (device_stop(gadget))
		goto out;
	if (!strcmp(action, "stop")) {
		rc = 0; goto out;
	}
	if (!strcmp(mode, "host")) {
		active = overlay_active();
		if (active >= 0 && (!active || !overlay_set(false)))
			rc = marker("/usb.mode", "host");
		goto out;
	}
	rc = device_create(parent, gadget, mode, serial);
	if (rc) {
		if (device_stop(gadget))
			config_error("USB setup cleanup failed.");
		active = overlay_active();
		if (active < 0 || (active && overlay_set(false)))
			config_error("Could not restore USB host mode.");
	}
out:
	if (fd >= 0)
		close(fd);
	free(lock); free(conf); free(gadget);
	return rc;
}
