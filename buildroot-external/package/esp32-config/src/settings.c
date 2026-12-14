// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include "settings.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

const char *config_root(void)
{
	const char *p = getenv("ESP32_CONFIG_ROOT");
	return p ? p : "";
}

const char *config_run(void)
{
	const char *p = getenv("ESP32_CONFIG_RUN_DIR");
	return p ? p : "/run/esp32-config";
}

char *config_path(const char *base, const char *path)
{
	char *result;
	return asprintf(&result, "%s%s", base, path) < 0 ? NULL : result;
}

int config_error(const char *message)
{
	fprintf(stderr, "esp32-config: %s\n", message);
	return 1;
}

int config_mkdir(const char *path, mode_t mode)
{
	struct stat st;
	char *copy = strdup(path);
	int ret = -1;

	if (!copy)
		return -1;
	for (char *p = copy + (*copy == '/'); ; p++) {
		if (*p == '/' || *p == '\0') {
			char c = *p;

			*p = '\0';
			if (*copy && mkdir(copy, mode) &&
			    (errno != EEXIST || stat(copy, &st) || !S_ISDIR(st.st_mode)))
				break;
			*p = c;
			if (!c) {
				ret = 0;
				break;
			}
		}
	}
	free(copy);
	return ret;
}

int config_save(const char *path, mode_t mode, const char *format, ...)
{
	struct stat st;
	char *resolved = NULL, *tmp = NULL, *parent = NULL, *slash;
	int fd = -1, ret = -1;
	bool created = false;
	va_list ap;

	if (!path)
		goto out;
	if (!lstat(path, &st) && S_ISLNK(st.st_mode)) {
		resolved = realpath(path, NULL);
		if (!resolved)
			goto out;
		path = resolved;
	}
	if (!(parent = strdup(path)))
		goto out;
	slash = strrchr(parent, '/');
	if (slash && slash != parent) {
		*slash = '\0';
		if (config_mkdir(parent, 0755))
			goto out;
	}
	if (asprintf(&tmp, "%s.XXXXXX", path) < 0)
		goto out;
	fd = mkstemp(tmp);
	if (fd < 0)
		goto out;
	created = true;
	va_start(ap, format);
	ret = vdprintf(fd, format, ap);
	va_end(ap);
	if (ret < 0 || fchmod(fd, mode) || fsync(fd)) {
		ret = -1;
		goto out;
	}
	ret = close(fd);
	fd = -1;
	if (!ret)
		ret = rename(tmp, path);
out:
	if (ret && created)
		unlink(tmp);
	if (fd >= 0)
		close(fd);
	free(parent);
	free(tmp);
	free(resolved);
	return ret;
}

char *config_read(const char *path, size_t max)
{
	FILE *fp = path ? fopen(path, "r") : NULL;
	char *text = NULL;

	if (fp) {
		text = malloc(max + 1);
		if (text) {
			size_t len = fread(text, 1, max, fp);
			text[len] = '\0';
			if (ferror(fp) || (len == max && fgetc(fp) != EOF)) {
				free(text);
				text = NULL;
			}
		}
		fclose(fp);
	}
	return text;
}

int config_exec(char *const args[])
{
	pid_t pid;
	int status, rc, count = 0;
	char **dup_args;

	if (!args || !args[0])
		return 1;
	while (args[count])
		count++;
	/*
	 * Copy argv strings off flash .rodata onto the heap: on P4 CramFS XIP,
	 * strnlen_user(MAX_ARG_STRLEN) probes 2 MiB via access_ok(), which
	 * rejects .rodata pointers within 2 MiB of P4_MMU_FLASH_XIP_END.
	 */
	dup_args = calloc((size_t)count + 1, sizeof(*dup_args));
	if (!dup_args)
		return 1;
	for (int i = 0; i < count; i++) {
		dup_args[i] = strdup(args[i]);
		if (!dup_args[i]) {
			while (--i >= 0)
				free(dup_args[i]);
			free(dup_args);
			return 1;
		}
	}

	rc = posix_spawnp(&pid, dup_args[0], NULL, NULL, dup_args, environ);
	for (int i = 0; i < count; i++)
		free(dup_args[i]);
	free(dup_args);
	if (rc) {
		fprintf(stderr, "esp32-config: %s: %s\n", args[0], strerror(rc));
		return rc == ENOENT ? 127 : 126;
	}
	do {
		rc = waitpid(pid, &status, 0);
	} while (rc < 0 && errno == EINTR);
	return rc < 0 || !WIFEXITED(status) ? 1 : WEXITSTATUS(status);
}

int config_service(const char *service, const char *action)
{
	char *path = config_path(config_root(), service);
	char *args[] = {path, (char *)action, NULL};
	int ret = path ? config_exec(args) : 1;

	free(path);
	return ret;
}

static bool allowed(const char *word, const char *punctuation)
{
	return *word && strspn(word, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == strlen(word) ?
		true : (*word && strspn(word, punctuation) == strlen(word));
}

static bool clean(const char *word, const char *punctuation)
{
	if (!*word)
		return false;
	for (; *word; word++) {
		char c[2] = {*word, '\0'};
		if (!allowed(c, punctuation))
			return false;
	}
	return true;
}

static int timezone(const char *name)
{
	const char *override = getenv("ESP32_CONFIG_ZONEINFO_DIR");
	char *zone = config_path(config_root(), "/usr/share/zoneinfo");
	char *local = config_path(config_root(), "/persist/etc/localtime");
	char *record = config_path(config_root(), "/persist/etc/timezone");
	char *target = config_path("/usr/share/zoneinfo/", name), *actual = NULL, *tmp = NULL;
	struct stat st;
	int fd, ret = 1;

	if (!clean(name, "_+/-") || *name == '/' || strstr(name, "..")) {
		config_error("Invalid timezone name.");
		goto out;
	}
	if ((!zone && !override) || !local || !record || !target ||
	    asprintf(&actual, "%s/%s", override ? override : zone, name) < 0)
		goto out;
	if (stat(actual, &st) || !S_ISREG(st.st_mode)) {
		config_error("Timezone is not installed.");
		goto out;
	}
	if (!config_persist(config_root())) {
		config_error("/persist is not mounted.");
		goto out;
	}
	if (asprintf(&tmp, "%s.XXXXXX", local) < 0 || (fd = mkstemp(tmp)) < 0)
		goto out;
	close(fd);
	if (unlink(tmp) || symlink(target, tmp))
		goto out;
	if (rename(tmp, local)) {
		unlink(tmp);
		goto out;
	}
	ret = config_save(record, 0644, "%s\n", name) != 0;
out:
	free(tmp); free(zone); free(local); free(record); free(target); free(actual);
	return ret;
}

static bool ipv4(const char *value)
{
	struct in_addr address;
	return inet_pton(AF_INET, value, &address) == 1;
}

static int netconf(int argc, char **argv)
{
	const char *name = argv[0], *gw = "";
	const char *wpa = !strcmp(name, "wlan0") ? "  wpa-conf /persist/etc/wpa_supplicant.conf\n" : "";
	char *path = NULL, *resolv = NULL, *input = NULL, *dns = NULL;
	size_t size = 0;
	int ret = 1;

	if (!clean(name, "_.-") || strlen(name) >= 16 || !strcmp(name, ".") || !strcmp(name, ".."))
		return config_error("Invalid interface name.");
	if (argc > 1 && (!ipv4(argv[1]) || !ipv4(argv[2])))
		return config_error("Invalid IPv4 address or netmask.");
	if (argc > 3 && *argv[3] && strcmp(argv[3], "-") && !ipv4(gw = argv[3]))
		return config_error("Invalid gateway address.");
	if (argc > 4 && *argv[4]) {
		FILE *out;
		char *save;
		bool valid = true;

		input = strdup(argv[4]);
		if (!input || !(out = open_memstream(&dns, &size)))
			goto out;
		for (char *word = strtok_r(input, " \t", &save); word;
		     word = strtok_r(NULL, " \t", &save))
			if (!ipv4(word) || fprintf(out, "nameserver %s\n", word) < 0) {
				valid = false;
				break;
			}
		if (fclose(out) || !valid || !size) {
			config_error("Invalid DNS list.");
			goto out;
		}
	}
	if (!config_persist(config_root())) {
		config_error("/persist is not mounted.");
		goto out;
	}
	if (asprintf(&path, "%s/etc/network/interfaces.d/%s", config_root(), name) < 0)
		goto out;
	resolv = config_path(config_root(), "/persist/etc/resolv.static");
	if (!resolv)
		goto out;
	if (argc == 1) {
		if (config_save(path, 0644, "auto %s\niface %s inet dhcp\n  hostname $(hostname)\n%s",
				name, name, wpa) || (unlink(resolv) && errno != ENOENT))
			goto out;
	} else {
		if (config_save(path, 0644, "auto %s\niface %s inet static\n  address %s\n  netmask %s\n%s%s%s%s",
				name, name, argv[1], argv[2], *gw ? "  gateway " : "", gw,
				*gw ? "\n" : "", wpa))
			goto out;
		if (dns && config_save(resolv, 0644, "%s", dns))
			goto out;
		if (dns && !*config_root())
			(void)config_save("/run/resolv.conf", 0644, "%s", dns);
	}
	ret = *config_root() || access("/etc/init.d/S40network", X_OK) ? 0 :
		config_service("/etc/init.d/S40network", "restart");
out:
	free(path); free(resolv); free(input); free(dns);
	return ret;
}

static int configure_service(bool startup, int argc, char **argv)
{
	const char *service = startup ? "/etc/init.d/S95userapp" : "/etc/init.d/S47ntpd";
	char *path, *data = NULL;
	size_t len = 0;
	FILE *out;
	int ret;

	if (argc == 1 && (!strcmp(argv[0], "enable") || !strcmp(argv[0], "disable"))) {
		bool enable = !strcmp(argv[0], "enable");

		path = config_path(config_root(), startup ? "/etc/default/userapp" : "/etc/default/ntpd");
		ret = config_save(path, 0644, "ENABLED=%d\n", enable);
		free(path);
		if (ret)
			return 1;
		return *config_root() ? 0 : config_service(service, enable ? "restart" : "stop") && enable;
	}
	if (startup && argc == 1 && (!strcmp(argv[0], "start") || !strcmp(argv[0], "stop") ||
				       !strcmp(argv[0], "restart")))
		return config_service(service, argv[0]);
	if (startup && argc == 2 && !strcmp(argv[0], "set") && *argv[1]) {
		path = config_path(config_root(), "/usr/local/bin/startup-program");
		ret = config_save(path, 0755, "#!/bin/sh\nexec %s\n", argv[1]);
		free(path);
		return ret != 0;
	}
	if (startup || argc < 2 || strcmp(argv[0], "servers"))
		return 2;
	for (int i = 1; i < argc; i++)
		if (!clean(argv[i], ".:-"))
			return config_error("Invalid NTP server.");
	out = open_memstream(&data, &len);
	if (!out)
		return 1;
	for (int i = 1; i < argc; i++)
		fprintf(out, "server %s\n", argv[i]);
	if (fclose(out)) {
		free(data);
		return 1;
	}
	path = config_path(config_root(), "/etc/ntp.conf");
	ret = config_save(path, 0644, "%s", data);
	free(data);
	free(path);
	if (!ret && !*config_root())
		(void)config_service(service, "restart");
	return ret != 0;
}

static int fstab(bool add, int argc, char **argv)
{
	const char *point = argv[add ? 1 : 0];
	char *path = NULL, *data = NULL, *new = NULL, *lock = NULL, *save;
	size_t len;
	FILE *out;
	int fd = -1, ret = 1;

	if (*point != '/' || !*argv[0] || (add && *argv[0] == '#'))
		return config_error("Invalid mount entry.");
	for (int i = 0; i < argc; i++) {
		if (!*argv[i])
			return config_error("Invalid mount entry.");
		for (const char *p = argv[i]; *p; p++)
			if (isspace((unsigned char)*p) || iscntrl((unsigned char)*p))
				return config_error("Invalid mount entry.");
	}
	if (!config_persist(config_root()))
		return config_error("/persist is not mounted.");
	lock = config_path(config_run(), "/fstab.lock");
	path = config_path(config_root(), "/persist/etc/fstab.extra");
	if (!path || !lock || config_mkdir(config_run(), 0700))
		goto out;
	fd = open(lock, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0 || flock(fd, LOCK_EX))
		goto out;
	if (!access(path, F_OK)) {
		if (!(data = config_read(path, 65536)))
			goto out;
	} else if (errno != ENOENT)
		goto out;
	else if (!add) {
		ret = 0;
		goto out;
	}
	out = open_memstream(&new, &len);
	if (!out)
		goto out;
	for (char *line = data ? strtok_r(data, "\n", &save) : NULL; line;
	     line = strtok_r(NULL, "\n", &save)) {
		const char *s = line + strspn(line, " \t");
		if (*s && *s != '#') {
			s += strcspn(s, " \t");
			s += strspn(s, " \t");
			size_t n = strcspn(s, " \t");

			if (strlen(point) == n && !strncmp(point, s, n))
				continue;
		}
		fprintf(out, "%s\n", line);
	}
	if (add)
		fprintf(out, "%s %s %s %s 0 0\n", argv[0], point,
			argc > 2 ? argv[2] : "auto", argc > 3 ? argv[3] : "defaults");
	if (fclose(out) == 0)
		ret = config_save(path, 0644, "%s", new) != 0;
out:
	if (fd >= 0)
		close(fd);
	free(path); free(data); free(new); free(lock);
	return ret;
}

static int zram(int argc, char **argv)
{
	const char *sys = getenv("ESP32_CONFIG_SYS_DIR");
	char *disksize, *reset;
	struct stat st;
	int ret = 1;

	if (argc < 1)
		return 2;
	if (strcmp(argv[0], "enable") && strcmp(argv[0], "disable") &&
	    strcmp(argv[0], "size"))
		return 2;
	if (!strcmp(argv[0], "size")) {
		char *end;
		long mb;

		if (argc != 2)
			return 2;
		mb = strtol(argv[1], &end, 10);
		if (!*argv[1] || *end || mb < 1 || mb > 64)
			return config_error("Size must be 1..64 MiB.");
	} else if (argc != 1) {
		return 2;
	}

	disksize = config_path(sys ? sys : config_root(),
			       sys ? "/block/zram0/disksize" : "/sys/block/zram0/disksize");
	reset = config_path(sys ? sys : config_root(),
			    sys ? "/block/zram0/reset" : "/sys/block/zram0/reset");
	if (!disksize || !reset || stat(disksize, &st)) {
		free(disksize);
		free(reset);
		return config_error("zram0 is not available in this image.");
	}
	if (*config_root()) {
		free(disksize);
		free(reset);
		return config_error("zram operations require a live system.");
	}
	if (!strcmp(argv[0], "disable")) {
		char *args[] = {"swapoff", "/dev/zram0", NULL};
		ret = config_exec(args);
	} else if (!strcmp(argv[0], "enable")) {
		char *on[] = {"swapon", "/dev/zram0", NULL};
		char *mk[] = {"mkswap", "/dev/zram0", NULL};
		char *cur = config_read(disksize, 32);

		if (config_exec(on) == 0)
			ret = 0;
		else if ((!cur || strtoul(cur, NULL, 10) == 0) &&
			 (!config_save(disksize, 0644, "8M\n") && config_exec(mk) == 0))
			ret = config_exec(on);
		else if (cur && strtoul(cur, NULL, 10) > 0)
			ret = config_exec(on);
		free(cur);
	} else {
		char *off[] = {"swapoff", "/dev/zram0", NULL};
		char *mk[] = {"mkswap", "/dev/zram0", NULL};
		char *on[] = {"swapon", "/dev/zram0", NULL};

		(void)config_exec(off);
		if (!config_save(reset, 0644, "1\n") &&
		    !config_save(disksize, 0644, "%sM\n", argv[1]) &&
		    !config_exec(mk))
			ret = config_exec(on);
	}
	free(disksize);
	free(reset);
	return ret;
}

static int radio(const char *mode)
{
	char *path;
	int ret;

	if (!strcmp(mode, "start") || !strcmp(mode, "stop") || !strcmp(mode, "restart"))
		return config_service("/etc/init.d/S00s31-radio", mode);
	if (!strcmp(mode, "off") || !strcmp(mode, "disabled")) {
		path = config_path(config_root(), "/etc/modprobe.d/esp32s31-radio.conf");
		ret = config_save(path, 0644,
				  "# Radio disabled by esp32-config.\n"
				  "blacklist esp32s31_radio\n"
				  "options esp32s31_radio mode=off direct_hci=0\n");
		free(path);
		return ret != 0;
	}
	if (!strcmp(mode, "bt"))
		mode = "bluetooth";
	if (strcmp(mode, "combo") && strcmp(mode, "wifi") && strcmp(mode, "bluetooth"))
		return 2;
	path = config_path(config_root(), "/etc/modprobe.d/esp32s31-radio.conf");
	ret = config_save(path, 0644, "options esp32s31_radio mode=%s direct_hci=0\n",
			  !strcmp(mode, "bluetooth") ? "bt" : mode);
	free(path);
	return ret != 0;
}

static bool parse_perf_line(const char *text, bool *enabled)
{
	bool value = false, found = false;
	char *copy = text ? strdup(text) : NULL, *save = NULL;

	for (char *line = copy ? strtok_r(copy, "\r\n", &save) : NULL; line;
	     line = strtok_r(NULL, "\r\n", &save)) {
		line += strspn(line, " \t");
		if (!strncmp(line, "DISABLE_PAGE_PERMISSION_PROTECTION=", 35)) {
			const char *v = line + 35;

			if (*v == '0' && (!v[1] || isspace((unsigned char)v[1]))) {
				value = false;
				found = true;
			} else if (*v == '1' && (!v[1] || isspace((unsigned char)v[1]))) {
				value = true;
				found = true;
			}
		}
	}
	free(copy);
	if (found)
		*enabled = value;
	return found;
}

static bool read_live_trusted(bool *enabled)
{
	char *path = config_path(config_root(), "/proc/p4mmu_trusted_rwx");
	char *text = config_read(path, 8192), *save = NULL;
	bool found = false;

	for (char *line = text ? strtok_r(text, "\r\n", &save) : NULL; line;
	     line = strtok_r(NULL, "\r\n", &save)) {
		if (!strncmp(line, "trusted_enabled=", 16)) {
			*enabled = line[16] != '0';
			found = true;
			break;
		}
	}
	free(text);
	free(path);
	return found;
}

static int write_live_trusted(bool enable)
{
	char *path = config_path(config_root(), "/proc/p4mmu_trusted_rwx");
	const char *val = enable ? "1\n" : "0\n";
	int fd, ret = 0;

	if (!path)
		return 1;
	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		if (*config_root() && errno == ENOENT) {
			free(path);
			return 0;
		}
		free(path);
		return config_error("Could not open /proc/p4mmu_trusted_rwx.");
	}
	if (write(fd, val, 2) != 2) {
		if (errno == EOPNOTSUPP)
			ret = config_error("Kernel enforces per-page PMP protection (trusted RWX is not supported).");
		else
			ret = config_error("Could not update /proc/p4mmu_trusted_rwx.");
	}
	if (close(fd) && !ret)
		ret = 1;
	free(path);
	return ret;
}

bool config_perf_status(bool *saved, bool *live)
{
	char *path = config_path(config_root(), "/persist/etc/esp32-conf/performance.conf");
	char *text = config_read(path, 4096);
	bool val = false;

	(void)parse_perf_line(text, &val);
	if (saved)
		*saved = val;
	if (live && !read_live_trusted(live))
		*live = val;
	free(text);
	free(path);
	return true;
}

int config_perf(int argc, char **argv)
{
	const char *arg = argc ? argv[0] : "status";
	bool saved = false, live = false, target;
	char *path;
	int ret = 0;

	if (argc > 1)
		return 2;
	if (config_soc() != 4)
		return config_error("Only available on P4.");
	config_perf_status(&saved, &live);
	if (!strcmp(arg, "status")) {
		printf("disable_page_permission_protection=%d (saved=%d)\n",
		       live ? 1 : 0, saved ? 1 : 0);
		return 0;
	}
	if (!strcmp(arg, "apply"))
		return write_live_trusted(saved);
	if (!strcmp(arg, "enable") || !strcmp(arg, "on") || !strcmp(arg, "1"))
		target = true;
	else if (!strcmp(arg, "disable") || !strcmp(arg, "off") || !strcmp(arg, "0"))
		target = false;
	else
		return 2;

	if (!config_persist(config_root()))
		return config_error("/persist is not mounted.");
	ret = write_live_trusted(target);
	if (ret)
		return ret;
	path = config_path(config_root(), "/persist/etc/esp32-conf/performance.conf");
	if (!path || config_save(path, 0644,
				 "DISABLE_PAGE_PERMISSION_PROTECTION=%d\n",
				 target ? 1 : 0))
		ret = config_error("Could not save performance configuration.");
	free(path);
	return ret;
}

int config_settings(const char *name, int argc, char **argv)
{
	if (!strcmp(name, "do_timezone") && argc == 1)
		return timezone(argv[0]);
	if ((!strcmp(name, "do_network_dhcp") && argc == 1) ||
	    (!strcmp(name, "do_network_static") && argc >= 3 && argc <= 5))
		return netconf(argc, argv);
	if (!strcmp(name, "do_wifi") && argc >= 1 && argc <= 2)
		return config_wifi(argc, argv);
	if (!strcmp(name, "do_radio") && argc == 1)
		return radio(argv[0]);
	if (!strcmp(name, "do_performance"))
		return config_perf(argc, argv);
	if (!strcmp(name, "do_zram"))
		return zram(argc, argv);
	if (!strcmp(name, "do_ntp") && argc >= 1)
		return configure_service(false, argc, argv);
	if (!strcmp(name, "do_startup") && argc >= 1 && argc <= 2)
		return configure_service(true, argc, argv);
	if (!strcmp(name, "do_fstab_add") && argc >= 2 && argc <= 4)
		return fstab(true, argc, argv);
	if (!strcmp(name, "do_fstab_remove") && argc == 1)
		return fstab(false, argc, argv);
	return 2;
}
