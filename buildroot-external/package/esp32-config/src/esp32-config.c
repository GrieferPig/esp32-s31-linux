// SPDX-License-Identifier: GPL-2.0-only
/* Single-process entry point for the ESP32 configuration tools. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <mntent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/reboot.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include "settings.h"


int esp32_dt_main(int argc, char **argv);
int esp32_overlay_main(int argc, char **argv);

int config_soc(void)
{
	static const char node[] = "/sys/firmware/devicetree/base/compatible";
	const char *root = getenv("ESP32_CONFIG_ROOT");
	char compatible[4096], *path;
	size_t n;
	int soc = 0;
	FILE *fp;

	if (!root)
		root = "";
	n = strlen(root) + sizeof(node);
	path = malloc(n);
	if (!path)
		return 0;
	snprintf(path, n, "%s%s", root, node);
	fp = fopen(path, "rb");
	free(path);
	if (!fp)
		return 0;
	n = fread(compatible, 1, sizeof(compatible), fp);
	fclose(fp);
	for (size_t i = 0; i < n;) {
		const char *token = compatible + i;
		const char *end = memchr(token, '\0', n - i);

		if (!end)
			break;
		if (!strcmp(token, "espressif,esp32p4"))
			soc = 4;
		else if (!strcmp(token, "espressif,esp32s31") && !soc)
			soc = 31;
		i += (size_t)(end - token) + 1;
	}
	return soc;
}

bool config_persist(const char *root)
{
	struct mntent *ent;
	FILE *mounts;
	struct stat st;
	char *path;
	bool found = false;

	if (*root) {
		if (asprintf(&path, "%s/persist/etc", root) < 0)
			return false;
		found = !stat(path, &st) && S_ISDIR(st.st_mode);
		free(path);
		return found;
	}

	mounts = setmntent("/proc/self/mounts", "r");
	if (!mounts)
		return false;
	while ((ent = getmntent(mounts))) {
		if (!strcmp(ent->mnt_dir, "/persist")) {
			found = true;
			break;
		}
	}
	endmntent(mounts);
	return found;
}

static bool valid_hostname(const char *name)
{
	size_t len = strlen(name);

	return len && len <= 63 && name[0] != '-' && name[len - 1] != '-' &&
	       strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") == len;
}

static int configure_hostname(const char *name)
{
	const char *root = getenv("ESP32_CONFIG_ROOT");
	size_t len = strlen(name);
	char *path;
	int ret;

	if (!valid_hostname(name)) {
		fputs("esp32-config: invalid hostname (1–63 letters, digits or hyphens)\n", stderr);
		return 1;
	}
	if (!root)
		root = "";
	if (!config_persist(root)) {
		fputs("esp32-config: /persist is not mounted\n", stderr);
		return 1;
	}
	if (asprintf(&path, "%s/persist/etc/hostname", root) < 0)
		return 1;
	ret = config_save(path, 0644, "%s\n", name);
	free(path);
	if (ret)
		return 1;
	if (!*root && sethostname(name, len)) {
		perror("esp32-config: sethostname");
		return 1;
	}
	return 0;
}


static int dt_copy_to_stdout(const char *path)
{
	FILE *fp = fopen(path, "rb");
	char bytes[4096];
	size_t n;
	int ret = 1;

	if (!fp)
		return 1;
	while ((n = fread(bytes, 1, sizeof(bytes), fp)))
		if (fwrite(bytes, 1, n, stdout) != n)
			goto out;
	ret = ferror(fp) || fflush(stdout);
out:
	fclose(fp);
	return ret;
}

static int dt_backend(const char *command, const char *input, int argc, char **argv)
{
	char **args = calloc((size_t)argc + 4, sizeof(*args));
	int ret;

	if (!args)
		return 1;
	args[0] = "esp32-config dt";
	args[1] = (char *)command;
	args[2] = (char *)input;
	for (int i = 0; i < argc; i++)
		args[3 + i] = argv[i];
	ret = esp32_dt_main(argc + 3, args);
	free(args);
	return ret;
}

static int dt_command(int argc, char **argv)
{
	const char *root = getenv("ESP32_CONFIG_ROOT");
	const char *run = getenv("ESP32_CONFIG_RUN_DIR");
	const char *command, *input;
	char *dir = NULL, *saved = NULL, *base = NULL, *lock = NULL, *draft = NULL;
	int fd = -1, copy = -1, lock_fd = -1;
	int ret = 1;
	bool mutates, created = false;

	if (argc < 1)
		return 2;
	command = *argv++;
	argc--;
	mutates = !strcmp(command, "save") || !strcmp(command, "discard");
	if ((!strcmp(command, "save") && argc < 3) ||
	    (!strcmp(command, "discard") && argc != 0))
		return 2;
	if (!root)
		root = "";
	if (!run)
		run = "/run/esp32-config";
	if (asprintf(&dir, "%s/persist/etc/esp32-conf", root) < 0 ||
	    asprintf(&saved, "%s/device-tree.dtb", dir) < 0 ||
	    asprintf(&base, "%s/sys/firmware/fdt", root) < 0)
		goto out;
	if (mutates) {
		if (!config_persist(root)) {
			fputs("esp32-config: /persist is not mounted\n", stderr);
			goto out;
		}
		if (config_mkdir(run, 0700) ||
		    asprintf(&lock, "%s/device-tree.lock", run) < 0)
			goto out;
		lock_fd = open(lock, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
		if (lock_fd < 0 || flock(lock_fd, LOCK_EX))
			goto out;
	}
	input = access(saved, F_OK) ? base : saved;
	if (!strcmp(command, "discard")) {
		ret = unlink(saved) && errno != ENOENT;
	} else if (!strcmp(command, "export")) {
		ret = argc ? 2 : dt_copy_to_stdout(input);
	} else if (!strcmp(command, "save")) {
		if (config_mkdir(dir, 0755) ||
		    asprintf(&draft, "%s/device-tree.XXXXXX", dir) < 0)
			goto out;
		fd = mkstemp(draft);
		if (fd < 0)
			goto out;
		created = true;
		copy = dup(STDOUT_FILENO);
		if (copy < 0 || fflush(stdout) || dup2(fd, STDOUT_FILENO) < 0)
			goto out;
		ret = dt_backend("set", input, argc, argv);
		if (fflush(stdout) || fsync(fd))
			ret = 1;
		if (dup2(copy, STDOUT_FILENO) < 0)
			ret = 1;
		if (!ret && rename(draft, saved))
			ret = 1;
	} else if (!strcmp(command, "nodes") || !strcmp(command, "properties") ||
		   !strcmp(command, "get")) {
		ret = dt_backend(command, input, argc, argv);
	} else {
		ret = 2;
	}

out:
	if (copy >= 0)
		close(copy);
	if (fd >= 0)
		close(fd);
	if (created && ret)
		unlink(draft);
	if (lock_fd >= 0)
		close(lock_fd);
	free(draft);
	free(lock);
	free(base);
	free(saved);
	free(dir);
	return ret;
}

static int overlay_cli(int argc, char **argv)
{
	int soc = config_soc();

	if (!soc)
		return config_error("Unsupported or missing board compatible.");
	if (argc < 1)
		return 2;
	if (soc == 31 && argc >= 1 &&
	    ((((!strcmp(argv[0], "apply") || !strcmp(argv[0], "remove")) && argc >= 2) &&
	      (!strncmp(argv[1], "sdmmc", 5) || !strcmp(argv[1], "--all"))) ||
	     !strcmp(argv[0], "remove-all"))) {
		const char *proc = getenv("ESP32_CONFIG_PROC_DIR");

		for (unsigned i = 0; i < 2; i++) {
			char *file = config_path(proc ? proc : "/proc", i ? "/swaps" : "/mounts");
			FILE *fp = file ? fopen(file, "r") : NULL;
			char line[4096];
			bool busy = false;

			free(file);
			if (!fp)
				return config_error("Cannot check mounted SDMMC media.");
			while (fgets(line, sizeof(line), fp))
				if (!strncmp(line, "/dev/mmcblk", 11)) {
					busy = true;
					break;
				}
			busy |= ferror(fp) != 0;
			fclose(fp);
			if (busy)
				return config_error("SDMMC may be mounted or active as swap; refusing change.");
		}
	}
	char **args = calloc((size_t)argc + 2, sizeof(*args));
	int ret;

	if (!args)
		return 1;
	args[0] = "esp32-config overlay";
	memcpy(args + 1, argv, (size_t)argc * sizeof(*args));
	ret = esp32_overlay_main(argc + 1, args);
	free(args);
	return ret;
}

static int status(void)
{
	int soc = config_soc();
	struct utsname u;
	char *m = config_path(config_root(), "/sys/firmware/devicetree/base/model");
	char *h = config_path(config_root(), "/persist/etc/hostname");
	char *model = config_read(m, 256), *hostname = config_read(h, 256);
	char board[256];
	time_t now = time(NULL);

	printf("SoC: %s (%s)\n", soc == 31 ? "s31" : soc == 4 ? "p4" : "unknown",
	       model ? model : "ESP32");
	if (hostname)
		printf("Hostname: %s\n", strtok(hostname, "\r\n") ?: "");
	else if (!*config_root() && !gethostname(board, sizeof(board))) {
		board[sizeof(board) - 1] = '\0';
		printf("Hostname: %s\n", board);
	}
	if (!uname(&u))
		printf("Kernel: %s %s\n", u.sysname, u.release);
	puts(ctime(&now) ?: "");
	printf("Persist: %s\n", config_persist(config_root()) ? "mounted/ready" : "unavailable");
	if (!*config_root()) {
		char *net[] = {"ip", "address", "show", NULL};
		char *args[] = {"status", NULL};

		puts("\nNETWORK"); fflush(stdout);
		(void)config_exec(net);
		puts("\nSWAP"); (void)dt_copy_to_stdout("/proc/swaps");
		puts("\nMOUNTS"); (void)dt_copy_to_stdout("/proc/mounts");
		if (soc) {
			puts("\nOVERLAYS");
			(void)overlay_cli(1, args);
		}
	}
	m = (free(m), config_path(config_root(), "/persist/etc/esp32-conf/device-tree.dtb"));
	if (m && !access(m, F_OK))
		printf("Staged DTB: %s\n", m);
	free(m); free(h); free(model); free(hostname);
	return 0;
}

static int nonint(int argc, char **argv)
{
	if (argc >= 1) {
		const char *name = *argv++;
		argc--;
		if (!strcmp(name, "do_hostname") && argc == 1)
			return configure_hostname(argv[0]);
		if ((!strcmp(name, "do_dt_save") && argc >= 3) ||
		    (!strcmp(name, "do_dt_discard") && argc == 0) ||
		    (!strcmp(name, "do_overlay_enable") && argc >= 1) ||
		    (!strcmp(name, "do_overlay_disable") && argc == 1)) {
			char **args = calloc((size_t)argc + 2, sizeof(*args));
			bool dt = !strncmp(name, "do_dt_", 6);
			int ret;

			if (!args)
				return 1;
			args[0] = dt ? (argc ? "save" : "discard") :
				  (!strcmp(name, "do_overlay_enable") ? "apply" : "remove");
			memcpy(args + 1, argv, (size_t)argc * sizeof(*args));
			ret = dt ? dt_command(argc + 1, args) : overlay_cli(argc + 1, args);
			free(args);
			return ret;
		}
		if (!strcmp(name, "do_radio") && config_soc() != 31)
			return config_error("Only available on S31.");
		return config_settings(name, argc, argv);
	}
	return 2;
}

int config_dispatch(int argc, char **argv)
{
	const char *command = argc ? argv[0] : "";

	if (!strcmp(command, "nonint"))
		return nonint(argc - 1, argv + 1);
	if (!strcmp(command, "timezone") && argc == 2)
		return config_settings("do_timezone", 1, argv + 1);
	if (!strcmp(command, "status") && argc == 1)
		return status();
	if (!strcmp(command, "wifi-scan") && argc == 1)
		return config_wifi_scan();
	if (!strcmp(command, "password") && argc == 1) {
		char *args[] = {"passwd", NULL};
		return *config_root() ? config_error("Password change requires the live system.") :
			config_exec(args);
	}
	if (!strcmp(command, "date") && argc == 2) {
		char *args[] = {"date", "-s", argv[1], NULL};
		return *config_root() ? config_error("Clock set requires the live system.") : config_exec(args);
	}
	if (!strcmp(command, "reboot") && argc == 1) {
		if (*config_root())
			return config_error("Reboot requires the live system.");
		sync();
		return reboot(RB_AUTOBOOT) ? config_error("Reboot failed.") : 0;
	}
	if (!strcmp(command, "usb"))
		return config_soc() == 31 ? config_usb(argc - 1, argv + 1) :
			config_error("Only available on S31.");
	if (!strcmp(command, "radio") && argc == 2 &&
	    (!strcmp(argv[1], "start") || !strcmp(argv[1], "stop") || !strcmp(argv[1], "restart")))
		return config_soc() == 31 ? config_settings("do_radio", 1, argv + 1) :
			config_error("Only available on S31.");
	if (!strcmp(command, "performance"))
		return config_perf(argc - 1, argv + 1);
	if (!strcmp(command, "dt"))
		return dt_command(argc - 1, argv + 1);
	if (!strcmp(command, "dt-file")) {
		char *prog = argv[0];
		int ret;

		argv[0] = "esp32-config dt-file";
		ret = esp32_dt_main(argc, argv);
		argv[0] = prog;
		return ret;
	}
	if (!strcmp(command, "overlay"))
		return overlay_cli(argc - 1, argv + 1);
	if ((!strcmp(command, "apply") || !strcmp(command, "stop")) && argc == 2) {
		bool start = !strcmp(command, "apply");
		const char *action = start ? "restart" : "stop", *topic = argv[1];

		if (!strcmp(topic, "network"))
			return config_service("/etc/init.d/S40network", action);
		if (!strcmp(topic, "ntp"))
			return config_service("/etc/init.d/S47ntpd", action);
		if (!strcmp(topic, "startup"))
			return config_service("/etc/init.d/S95userapp", action);
		if (!strcmp(topic, "hostname") && start) {
			char *path = config_path(config_root(), "/persist/etc/hostname");
			char *name = config_read(path, 128);
			char *line = name ? strtok(name, "\r\n") : NULL;
			int ret = 1;

			if (line && valid_hostname(line))
				ret = !*config_root() ? (sethostname(line, strlen(line)) ?
					config_error("sethostname failed.") : 0) : 0;
			else
				config_error("Invalid or missing hostname.");
			free(name);
			free(path);
			return ret;
		}
		if (!strcmp(topic, "swap")) {
			char *args[] = {(char *)(start ? "enable" : "disable"), NULL};
			return config_settings("do_zram", 1, args);
		}
		if (!strcmp(topic, "performance") && start) {
			char *args[] = {"apply", NULL};
			return config_perf(1, args);
		}
		if (!strcmp(topic, "mounts") && start) {
			char *path = config_path(config_root(), "/persist/etc/fstab.extra");
			char *args[] = {"mount", "-a", "-T", path, NULL};
			int ret = *config_root() ? (access(path, R_OK) == 0 ? 0 : 1) :
				(path ? config_exec(args) : 1);

			free(path);
			return ret;
		}
	}
	return 2;
}

static void usage(FILE *fp)
{
	fputs("Usage: esp32-config [menu|status|interfaces|password]\n"
	      "       esp32-config timezone ZONE | apply SETTING | stop SETTING\n"
	      "       esp32-config usb status|configure MODE|apply|stop|menu\n"
	      "       esp32-config radio start|stop|restart\n"
	      "       esp32-config performance [status|enable|disable|apply]\n"
	      "       esp32-config dt COMMAND [ARG ...]\n"
	      "       esp32-config dt-file COMMAND [ARG ...]\n"
	      "       esp32-config overlay COMMAND [ARG ...]\n"
	      "       esp32-config nonint FUNC [ARG ...]\n"
	      "       esp32-config --help\n", fp);
}

int main(int argc, char **argv)
{
	const char *base = argc && argv[0] ? strrchr(argv[0], '/') : NULL;

	base = base ? base + 1 : (argc && argv[0] ? argv[0] : "");
	if (!strcmp(base, "esp32-dt"))
		return esp32_dt_main(argc, argv);
	if (!strcmp(base, "esp32-overlay") || !strcmp(base, "s31-overlay"))
		return esp32_overlay_main(argc, argv);
	if (argc == 2 && (!strcmp(argv[1], "--help") ||
			  !strcmp(argv[1], "-h") || !strcmp(argv[1], "help"))) {
		usage(stdout);
		return 0;
	}
	if (geteuid() != 0)
		return config_error("must be run as root.");
	umask(077);
	if (argc == 1 || (argc == 2 && !strcmp(argv[1], "menu")))
		return config_menu("main");
	if (argc == 2 && !strcmp(argv[1], "interfaces"))
		return config_menu("interfaces");
	if (argc == 3 && !strcmp(argv[1], "usb") && !strcmp(argv[2], "menu"))
		return config_soc() == 31 ? config_menu("usb") : config_error("Only available on S31.");
	return config_dispatch(argc - 1, argv + 1);
}
