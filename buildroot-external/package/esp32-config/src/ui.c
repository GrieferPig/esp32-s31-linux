// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include "settings.h"
#include <dirent.h>
#include <sys/stat.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#ifdef ESP32_CONFIG_WITH_DIALOG
#include <dialog.h>
#include <term.h>
#undef lines
#undef columns
static bool fullscreen;
#endif

enum { REPORT = 0, SHOW, CONFIRM, PASSWORD };
struct item {
	const char *tag, *title;
	const char *cmd[4];
	const char *prompt[6];
	unsigned optional;
	unsigned split;
	unsigned secret;
	unsigned mode;
};
struct section {
	const char *title;
	const struct item *items;
	size_t count;
};
#define ARRAY(a) (sizeof(a) / sizeof((a)[0]))

static const struct item system_items[] = {
	{"hostname", "Set hostname", {"nonint","do_hostname"}, {"Enter the new hostname"}},
	{"wifi", "Wireless LAN", {"nonint","do_wifi"}, {"SSID","Passphrase (blank for open network)"}, .optional=1, .secret=2},
	{"dhcp", "Configure DHCP", {"nonint","do_network_dhcp"}, {"Interface"}},
	{"static", "Configure static IPv4", {"nonint","do_network_static"},
	 {"Interface","IPv4 address","Netmask","Gateway (blank for none)","DNS servers (space-separated)"}, .optional=2},
	{"password", "Change password", {"password"}, {0}, .mode=PASSWORD},
	{"save-start", "Set startup command", {"nonint","do_startup","set"}, {"Command to run at boot"}},
	{"enable-start", "Enable startup command", {"nonint","do_startup","enable"}},
	{"disable-start", "Disable startup command", {"nonint","do_startup","disable"}},
	{"restart-start", "Restart startup command", {"apply","startup"}},
	{"stop-start", "Stop startup command", {"stop","startup"}},
	{"radio-mode", "S31: Set radio mode", {"nonint","do_radio"}, {"Mode: combo, wifi or bluetooth"}},
	{"radio-restart", "S31: Restart radio", {"radio","restart"}},
	{"radio-stop", "S31: Stop radio", {"radio","stop"}},
};

static const struct item interfaces_items[] = {
	{"dt-nodes", "List device tree nodes", {"dt","nodes"}, {0}, .mode=SHOW},
	{"dt-props", "List node properties", {"dt","properties"}, {"Node path"}, .mode=SHOW},
	{"dt-get", "Read a device tree property", {"dt","get"}, {"Node path","Property name"}, .mode=SHOW},
	{"dt-set", "Stage a device tree property", {"dt","save"}, {"Node path","Property name","Type: string, u32, hex or empty","Property value"}, .optional=1},
	{"dt-discard", "Discard staged device tree", {"dt","discard"}, {0}, .mode=CONFIRM},
	{"ov-list", "List available overlays", {"overlay","list"}, {0}, .mode=SHOW},
	{"ov-status", "Show active and saved overlay status", {"overlay","status"}, {0}, .mode=SHOW},
	{"ov-edit", "Configure a peripheral overlay"},
	{"usb", "S31: Configure USB host or gadget"},
};

static const struct item locale_items[] = {
	{"timezone", "Set timezone", {"timezone"}, {"Zoneinfo name (e.g. America/Los_Angeles)"}},
	{"ntp-on", "Enable NTP", {"nonint","do_ntp","enable"}},
	{"ntp-off", "Disable NTP", {"nonint","do_ntp","disable"}},
	{"ntp-peers", "Set NTP servers", {"nonint","do_ntp","servers"}, {"Space-separated hostnames or IPs"}, .split=1},
	{"clock", "Set system date", {"date"}, {"YYYY-MM-DD HH:MM:SS"}},
};

static const struct item storage_items[] = {
	{"mount-list", "List extra mounts", {"fstab-list"}, {0}, .mode=SHOW},
	{"mount-add", "Save extra mount", {"nonint","do_fstab_add"}, {"Device or UUID","Mount point","Filesystem (blank for auto)","Options (blank for defaults)"}, .optional=2},
	{"mount-remove", "Remove saved extra mount", {"nonint","do_fstab_remove"}, {"Mount point"}},
	{"mount-all", "Mount extra entries now", {"apply","mounts"}, {0}, .mode=CONFIRM},
};

static const struct item advanced_items[] = {
	{"performance", "Performance"},
	{"status", "System status", {"status"}, {0}, .mode=SHOW},
	{"reboot", "Reboot the system", {"reboot"}, {0}, .mode=CONFIRM},
};

static const struct item usb_items[] = {
	{"usb-status", "Show USB status", {"usb","status"}, {0}, .mode=SHOW},
	{"usb-host", "Save host role", {"usb","configure","host"}},
	{"usb-serial", "Save serial role", {"usb","configure","serial"}},
	{"usb-network", "Save network role", {"usb","configure","network"}},
	{"usb-apply", "Apply saved USB role (disconnects OTG)", {"usb","apply"}, {0}, .mode=CONFIRM},
	{"usb-stop", "Stop USB gadget", {"usb","stop"}, {0}, .mode=CONFIRM},
};

static const struct item root_items[] = {
	{"system", "System Options"}, {"interfaces", "Interfaces and Device Tree"},
	{"locale", "Localisation Options"}, {"storage", "Storage"},
	{"advanced", "Advanced Options and About"},
};
static const struct section sections[] = {
	{"ESP32 configuration", root_items, ARRAY(root_items)},
	{"System Options", system_items, ARRAY(system_items)},
	{"Interfaces", interfaces_items, ARRAY(interfaces_items)},
	{"Localisation Options", locale_items, ARRAY(locale_items)},
	{"Storage", storage_items, ARRAY(storage_items)},
	{"Advanced Options", advanced_items, ARRAY(advanced_items)},
	{"USB host or gadget", usb_items, ARRAY(usb_items)},
};

static char *input(const char *title, const char *prompt, bool secret)
{
#ifdef ESP32_CONFIG_WITH_DIALOG
	if (fullscreen) {
		dlg_clr_result();
		return dialog_inputbox(title, prompt, 9, 0, "", secret) == DLG_EXIT_OK &&
		       dialog_vars.input_result ? strdup(dialog_vars.input_result) : NULL;
	}
#endif
	char *line = NULL;
	size_t cap = 0;
	struct termios old, hidden;
	sigset_t hold, past;
	bool masked = false, noecho = false;
	ssize_t len;

	printf("%s: ", prompt);
	fflush(stdout);
	if (secret && !tcgetattr(STDIN_FILENO, &old)) {
		hidden = old;
		hidden.c_lflag &= ~ECHO;
		sigemptyset(&hold);
		sigaddset(&hold, SIGINT);
		sigaddset(&hold, SIGTERM);
		sigaddset(&hold, SIGHUP);
		sigaddset(&hold, SIGQUIT);
		sigaddset(&hold, SIGTSTP);
		masked = !sigprocmask(SIG_BLOCK, &hold, &past);
		noecho = masked && !tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden);
	}
	if (secret && !noecho) {
		if (masked)
			sigprocmask(SIG_SETMASK, &past, NULL);
		return NULL;
	}
	len = getline(&line, &cap, stdin);
	if (noecho) {
		tcsetattr(STDIN_FILENO, TCSAFLUSH, &old);
		sigprocmask(SIG_SETMASK, &past, NULL);
		puts("");
	}
	if (len < 0 || len > 65536) {
		free(line);
		return NULL;
	}
	line[strcspn(line, "\r\n")] = '\0';
	(void)title;
	return line;
}

static int choice(const struct section *page)
{
#ifdef ESP32_CONFIG_WITH_DIALOG
	if (fullscreen) {
		char **items = calloc(2 * page->count, sizeof(*items));
		int n = -1, h = page->count > 11 ? 11 : (int)page->count;

		if (!items)
			return -1;
		for (size_t i = 0; i < page->count; i++) {
			items[i * 2] = (char *)page->items[i].tag;
			items[i * 2 + 1] = (char *)page->items[i].title;
		}
		dlg_clr_result();
		if (dialog_menu(page->title, "Choose a setting", h + 8, 0, h, page->count, items)
		    == DLG_EXIT_OK && dialog_vars.input_result)
			for (size_t i = 0; i < page->count; i++)
				if (!strcmp(page->items[i].tag, dialog_vars.input_result)) {
					n = (int)i;
					break;
				}
		free(items);
		return n;
	}
#endif
	printf("\n%s\n", page->title);
	for (size_t i = 0; i < page->count; i++)
		printf("%zu) %s\n", i + 1, page->items[i].title);
	puts("0) Back");
	char *text = input(page->title, "Choice", false), *end;
	long n = text ? strtol(text, &end, 10) : 0;
	bool ok = text && !*end && n >= 1 && (size_t)n <= page->count;

	free(text);
	return ok ? (int)n - 1 : -1;
}

static void message(const char *title, const char *text)
{
#ifdef ESP32_CONFIG_WITH_DIALOG
	if (fullscreen) {
		dialog_msgbox(title, text, 8, 0, 1);
		return;
	}
#endif
	printf("%s: %s\n", title, text);
}

static bool confirm(const char *title)
{
#ifdef ESP32_CONFIG_WITH_DIALOG
	if (fullscreen) {
		int status;

		dialog_vars.defaultno = true;
		status = dialog_yesno(title, "Continue?", 8, 40);
		dialog_vars.defaultno = false;
		return status == DLG_EXIT_OK;
	}
#endif
	char *text = input(title, "Continue? [y/N]", false);
	bool okay = text && (!strcmp(text, "y") || !strcmp(text, "yes"));

	free(text);
	return okay;
}

static int execute(int argc, char **args)
{
	if (argc == 1 && !strcmp(args[0], "wifi-scan")) {
		char *scan[] = {"iw", "dev", "wlan0", "scan", NULL};

		return *config_root() ? 1 : config_exec(scan);
	}
	if (argc == 1 && !strcmp(args[0], "fstab-list")) {
		char *path = config_path(config_root(), "/persist/etc/fstab.extra");
		char *data = config_read(path, 65536);

		puts(data && *data ? data : "(empty)");
		free(data);
		free(path);
		return 0;
	}
	return config_dispatch(argc, args);
}

static void show(const char *title, int argc, char **argv)
{
#ifdef ESP32_CONFIG_WITH_DIALOG
	if (fullscreen) {
		FILE *tmp = tmpfile();
		int fd = dup(STDOUT_FILENO);

		if (tmp && fd >= 0 && !fflush(stdout) && dup2(fileno(tmp), STDOUT_FILENO) >= 0) {
			char path[64];

			(void)execute(argc, argv);
			fflush(stdout);
			if (dup2(fd, STDOUT_FILENO) >= 0) {
				snprintf(path, sizeof(path), "/proc/self/fd/%d", fileno(tmp));
				dialog_textbox(title, path, 0, 0);
			}
		}
		if (fd >= 0)
			close(fd);
		if (tmp)
			fclose(tmp);
		return;
	}
#endif
	printf("\n%s\n", title);
	(void)execute(argc, argv);
}

/* Backend output uses the same stable CLI data in both menu modes. */
static char *capture(int argc, char **argv)
{
	FILE *file = tmpfile();
	int saved = fflush(stdout) ? -1 : dup(STDOUT_FILENO);
	char *buffer = NULL;

	if (file && saved >= 0 && dup2(fileno(file), STDOUT_FILENO) >= 0) {
		int result = execute(argc, argv);
		int flushed = fflush(stdout);
		int restored = dup2(saved, STDOUT_FILENO);
		long bytes;

		if (!result && !flushed && restored >= 0 && !fseek(file, 0, SEEK_END) &&
		    (bytes = ftell(file)) >= 0 && bytes <= 65536 && !fseek(file, 0, SEEK_SET) &&
		    (buffer = malloc((size_t)bytes + 1))) {
			if (fread(buffer, 1, (size_t)bytes, file) != (size_t)bytes) {
				free(buffer);
				buffer = NULL;
			} else
				buffer[bytes] = '\0';
		}
	}
	if (saved >= 0)
		close(saved);
	if (file)
		fclose(file);
	return buffer;
}

static char *pick_list(const char *title, char *lines, const char *delim, const char *manual)
{
	struct item *items = calloc(129, sizeof(*items));
	struct section page = {title, items, 0};
	char *save, *selected = NULL;
	int i;

	if (!items)
		return NULL;
	for (char *row = lines ? strtok_r(lines, delim, &save) : NULL;
	     row && page.count < 128; row = strtok_r(NULL, delim, &save)) {
		items[page.count].tag = row;
		items[page.count++].title = row;
	}
	if (manual) {
		items[page.count].tag = "__manual__";
		items[page.count++].title = manual;
	}
	i = page.count ? choice(&page) : -1;
	if (i >= 0)
		selected = manual && !strcmp(items[i].tag, "__manual__") ?
			input(title, manual, false) : strdup(items[i].tag);
	free(items);
	return selected;
}

static char *pick_node(void)
{
	char *args[] = {"dt", "nodes", NULL};
	char *nodes = capture(2, args);
	char *path = nodes && *nodes ? pick_list("Device Tree Nodes", nodes, "\n", "Type custom DT node path") :
		input("Node Path", "Enter full DT node path (e.g. /chosen)", false);

	free(nodes);
	return path;
}

static char *directory_menu(const char *title, const char *path, const char *manual, bool timezone)
{
	struct dirent **entries = NULL;
	int count = scandir(path, &entries, NULL, alphasort);
	char *items = NULL, *result = NULL;
	size_t size;
	FILE *out = count > 0 ? open_memstream(&items, &size) : NULL;

	for (int i = 0; i < count; i++) {
		const char *name = entries[i]->d_name;
		char *full;
		struct stat st;
		bool valid = out && *name != '.' && !strpbrk(name, "\r\n") &&
			(timezone ? (!strchr(name, '.') && strcmp(name, "posix") && strcmp(name, "right")) :
			 strcmp(name, "lo"));

		if (valid && asprintf(&full, "%s/%s", path, name) >= 0) {
			if (!stat(full, &st) && (S_ISDIR(st.st_mode) || (timezone && S_ISREG(st.st_mode))))
				fprintf(out, "%s\n", name);
			free(full);
		}
		free(entries[i]);
	}
	free(entries);
	if (out && fclose(out)) {
		free(items);
		items = NULL;
	}
	result = pick_list(title, items, "\n", manual);
	free(items);
	return result;
}

static char *choose_timezone(void)
{
	const char *source = getenv("ESP32_CONFIG_ZONEINFO_DIR");
	char *base = source ? strdup(source) : config_path(config_root(), "/usr/share/zoneinfo");
	char *relative = strdup("");
	char *result = NULL;

	if (!base || !relative)
		goto out;
	for (unsigned depth = 0; depth < 8; depth++) {
		struct stat st;
		char *directory, *item, *path, *next;

		if (asprintf(&directory, "%s/%s", base, relative) < 0)
			break;
		item = directory_menu(depth ? "Timezone City or Region" : "Timezone Area", directory,
				      depth ? NULL : "Type a timezone name", true);
		free(directory);
		if (!item)
			break;
		if (*item == '/' || strstr(item, "..") ||
		    item[strspn(item, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/_+-")]) {
			message("Timezone", "Invalid timezone name.");
			free(item);
			break;
		}
		if (asprintf(&next, "%s%s%s", relative, *relative ? "/" : "", item) < 0) {
			free(item);
			break;
		}
		free(item);
		free(relative);
		relative = next;
		if (asprintf(&path, "%s/%s", base, relative) < 0)
			break;
		bool nested = !stat(path, &st) && S_ISDIR(st.st_mode);

		free(path);
		if (!nested) {
			result = relative;
			relative = NULL;
			break;
		}
	}
out:
	free(base);
	free(relative);
	return result;
}

static char *choose_interface(void)
{
	const char *source = getenv("ESP32_CONFIG_SYS_DIR");
	char *sys = source ? strdup(source) : config_path(config_root(), "/sys");
	char *path = sys ? config_path(sys, "/class/net") : NULL;
	char *result = path ? directory_menu("Network Interface", path, "Type a network interface", false) : NULL;

	free(sys);
	free(path);
	return result;
}

static char *choose_wifi(void)
{
	char *scan_args[] = {"wifi-scan", NULL};
	char *system = config_path(config_root(), "/sys/class/net/wlan0");
	bool can_scan = system && !*config_root() && !access(system, F_OK);
	char *result = NULL;

	free(system);
	if (can_scan && confirm("Scan for nearby Wi-Fi networks?")) {
		char *data = capture(1, scan_args);
		char *seen[20] = {NULL}, *walk, *lines = NULL;
		size_t n = 0, size;
		FILE *out = data ? open_memstream(&lines, &size) : NULL;

		for (char *row = out ? strtok_r(data, "\n", &walk) : NULL;
		     row && n < ARRAY(seen); row = strtok_r(NULL, "\n", &walk)) {
			row += strspn(row, " \t");
			if (strncmp(row, "SSID: ", 6) || !row[6] || strpbrk(row + 6, "\r\033"))
				continue;
			row += 6;
			size_t i = 0;

			while (i < n && strcmp(row, seen[i]))
				i++;
			if (i == n) {
				seen[n++] = row;
				fprintf(out, "%s\n", row);
			}
		}
		if (out && !fclose(out) && n)
			result = pick_list("Nearby Wi-Fi Networks", lines, "\n", "Enter the SSID manually");
		free(lines);
		free(data);
		if (n)
			return result;
	}
	return input("Wireless LAN", "SSID", false);
}

struct overlay_field {
	char *key, *value, *options, *label;
	bool route, editable, allocated;
};

static char *filter_managed_overlays(char *choices)
{
	const char *env_plat = getenv("ESP32_OVERLAY_PLATFORM");
	char *plat_path = env_plat && *env_plat ? strdup(env_plat) :
		config_path(config_root(), "/usr/lib/esp32-overlays/platform");
	char *plat = config_read(plat_path, 8192);
	char *filtered = NULL, *walk = NULL, *row;
	size_t size = 0;
	FILE *out;

	free(plat_path);
	if (!choices || !plat) {
		free(plat);
		return choices;
	}
	out = open_memstream(&filtered, &size);
	if (!out) {
		free(plat);
		return choices;
	}
	for (row = strtok_r(choices, "\n", &walk); row; row = strtok_r(NULL, "\n", &walk)) {
		char needle[96];

		snprintf(needle, sizeof(needle), "managed %s", row);
		bool hidden = false;
		char *p = plat;

		while ((p = strstr(p, needle))) {
			bool start_ok = p == plat || p[-1] == '\n';
			char end = p[strlen(needle)];

			if (start_ok && (end == '\0' || end == '\n' || end == ' ' || end == '\t')) {
				hidden = true;
				break;
			}
			p += strlen(needle);
		}
		if (!hidden)
			fprintf(out, "%s\n", row);
	}
	free(plat);
	if (fclose(out)) {
		free(filtered);
		return choices;
	}
	free(choices);
	return filtered;
}

static void overlay_edit(void)
{
	char *list_args[] = {"overlay", "list", NULL};
	char *choices = filter_managed_overlays(capture(2, list_args));
	char *name = choices ? pick_list("Peripheral Overlays", choices, "\n", NULL) : NULL;
	char *read_args[] = {"overlay", "describe", name, NULL};
	char *metadata = name ? capture(3, read_args) : NULL;
	char *table = metadata ? strdup(metadata) : NULL;
	char *walk = NULL;
	struct overlay_field *fields = calloc(128, sizeof(*fields));
	struct item *items = calloc(130, sizeof(*items));
	size_t count = 0;
	bool active = false, saved = false, unknown = false, known = false, enabled;
	const char *claims = "-", *resources = "-";

	free(choices);
	if (!fields || !items || !table) {
		if (name)
			message(name, "Could not read peripheral metadata.");
		goto out;
	}
	for (char *row = strtok_r(table, "\n", &walk); row; row = strtok_r(NULL, "\n", &walk)) {
		char *value = row, *kind = strsep(&value, "\t");

		if (!value)
			continue;
		if (!strcmp(kind, "active")) {
			active = !strcmp(value, "1");
			unknown = !strcmp(value, "unknown");
		} else if (!strcmp(kind, "saved"))
			saved = !strcmp(value, "1");
		else if (!strcmp(kind, "current_known"))
			known = !strcmp(value, "1");
		else if (!strcmp(kind, "gpio_claims"))
			claims = value;
		else if (!strcmp(kind, "resources"))
			resources = value;
		else if (!strcmp(kind, "parameter") || !strcmp(kind, "route")) {
			char *key = strsep(&value, "\t"), *def = strsep(&value, "\t");
			char *live = strsep(&value, "\t"), *persisted = strsep(&value, "\t");
			bool route = !strcmp(kind, "route");

			if (!value || !*key || !def || !live || !persisted || count == 128)
				goto out;
			fields[count++] = (struct overlay_field) {
				.key = key, .route = route, .options = value,
				.value = active && strcmp(live, "-") ? live :
					strcmp(persisted, "-") ? persisted : def,
				.editable = route ? !strncmp(value, "matrix-", 7) : *value != '\0',
			};
		}
	}
	if (unknown) {
		message(name, "The overlay manager is unavailable; no changes were made.");
		goto out;
	}
	enabled = active || saved;
	for (;;) {
		char title[240], state[80];
		struct section page = {title, items, 0};
		int map[130], i;

		snprintf(title, sizeof(title), "%s | running: %s | at boot: %s | GPIO: %.36s | resources: %.36s",
			 name, active ? "on" : "off", saved ? "on" : "off", claims, resources);
		snprintf(state, sizeof(state), "Enable overlay: %s", enabled ? "on" : "off");
		map[page.count] = -1;
		items[page.count++] = (struct item) {"enabled", state};
		if (enabled && (!active || known))
			for (size_t j = 0; j < count; j++) {
				struct overlay_field *f = &fields[j];

				free(f->label);
				if (asprintf(&f->label, "%s: %s%s", f->key, f->value, f->editable ? "" : " (fixed)") < 0) {
					f->label = NULL;
					goto out;
				}
				map[page.count] = (int)j;
				items[page.count++] = (struct item) {f->key, f->label};
			}
		map[page.count] = -2;
		items[page.count++] = (struct item) {"--save--", "Save and apply"};
		i = choice(&page);
		if (i < 0)
			break;
		if (map[i] == -1) {
			enabled = !enabled;
			continue;
		}
		if (map[i] == -2) {
			char *args[132] = {"overlay", enabled ? "apply" : "remove", name, NULL};
			int argc = 3, status = 1;
			char *latest;

			if (enabled && active && !known) {
				message(name, "Disable the overlay first because its current GPIO values are unavailable.");
				continue;
			}
			if (!confirm(name))
				continue;
			latest = capture(3, read_args);
			if (!latest || strcmp(latest, metadata)) {
				free(latest);
				message(name, "The overlay state changed while this page was open. Reopen it before saving.");
				break;
			}
			free(latest);
			if (!enabled && !active && !saved)
				break;
			if (enabled)
				for (size_t j = 0; j < count; j++) {
					const struct overlay_field *f = &fields[j];

					if (!f->editable)
						continue;
					if (asprintf(&args[argc], "%s=%s", f->key, f->value) < 0)
						goto release_args;
					argc++;
				}
			status = execute(argc, args);
release_args:
			while (argc > 3)
				free(args[--argc]);
			message(name, status ? "Could not apply overlay; no change was accepted." : "Overlay settings applied.");
			if (!status)
				break;
		} else {
			struct overlay_field *f = &fields[map[i]];
			char *values = f->editable && !f->route ? strdup(f->options) : NULL;
			char *value;

			if (!f->editable)
				continue;
			value = f->route ? input(f->key, "GPIO number", false) :
				pick_list(f->key, values, ",", NULL);
			free(values);
			if (!value)
				continue;
			if (!*value) {
				free(value);
				continue;
			}
			if (f->allocated)
				free(f->value);
			f->value = value;
			f->allocated = true;
		}
	}
out:
	for (size_t j = 0; j < count; j++) {
		if (fields[j].allocated)
			free(fields[j].value);
		free(fields[j].label);
	}
	free(fields); free(items); free(table); free(metadata); free(name);
}

static void performance_menu(void)
{
	static const char desc[] =
		"Trades per-page memory permission security for higher speed. "
		"Suitable for programs using multiple shared libraries, such as CPython.";

	for (;;) {
		bool saved = true, live = true;
		char label[96], prompt[256];
		struct item item = {"disable-page-perm", label};
		struct section page = {"Performance", &item, 1};
		int i;

		config_perf_status(&saved, &live);
		snprintf(label, sizeof(label),
			 "Disable page permission protection [%s]",
			 saved ? "ON" : "OFF");
#ifdef ESP32_CONFIG_WITH_DIALOG
		if (fullscreen) {
			char *items[2] = {(char *)item.tag, (char *)item.title};

			dlg_clr_result();
			snprintf(prompt, sizeof(prompt),
				 "%s\n\nLive state: %s | Saved: %s",
				 desc, live ? "ON" : "OFF", saved ? "ON" : "OFF");
			i = (dialog_menu(page.title, prompt, 13, 0, 3, 1, items) == DLG_EXIT_OK &&
			     dialog_vars.input_result &&
			     !strcmp(dialog_vars.input_result, item.tag)) ? 0 : -1;
		} else
#endif
		{
			printf("\n%s\n", desc);
			i = choice(&page);
		}
		if (i < 0)
			break;
		snprintf(prompt, sizeof(prompt),
			 "%s\n\n%s%s",
			 desc,
			 saved ? "Turn OFF \"Disable page permission protection\" (re-enable per-page protection)?" :
				 "Turn ON \"Disable page permission protection\"?",
#ifdef ESP32_CONFIG_WITH_DIALOG
			 fullscreen ? "" : " [y/N]"
#else
			 " [y/N]"
#endif
			 );
#ifdef ESP32_CONFIG_WITH_DIALOG
		if (fullscreen) {
			int status;

			dialog_vars.defaultno = saved;
			status = dialog_yesno("Disable page permission protection",
					      prompt, 12, 60);
			dialog_vars.defaultno = false;
			if (status != DLG_EXIT_OK)
				continue;
		} else
#endif
		{
			char *text = input("Disable page permission protection", prompt, false);
			bool okay = text && (!strcmp(text, "y") || !strcmp(text, "yes") ||
					     !strcmp(text, "Y"));
			free(text);
			if (!okay)
				continue;
		}
		{
			char *args[] = {"performance", saved ? "disable" : "enable", NULL};
			int rc = execute(2, args);

			message("Disable page permission protection",
				rc ? "Could not update performance setting." :
				(saved ? "Page permission protection enabled (option OFF)." :
				 "Page permission protection disabled (option ON)."));
		}
	}
}

static void perform(const struct item *item)
{
	char *args[72] = {NULL}, *answers[6] = {NULL};
	unsigned argc = 0, fixed = 0, count = 0, i;
	int status;

	while (fixed < ARRAY(item->cmd) && item->cmd[fixed]) {
		args[argc++] = (char *)item->cmd[fixed];
		fixed++;
	}
	while (count < ARRAY(item->prompt) && item->prompt[count])
		count++;
	for (i = 0; i < count; i++) {
		if (!i && !strcmp(item->cmd[0], "dt"))
			answers[i] = pick_node();
		else if (!i && !strcmp(item->tag, "wifi"))
			answers[i] = choose_wifi();
		else if (!i && !strcmp(item->tag, "timezone"))
			answers[i] = choose_timezone();
		else if (!i && (!strcmp(item->tag, "dhcp") || !strcmp(item->tag, "static")))
			answers[i] = choose_interface();
		else if (i == 2 && !strcmp(item->tag, "dt-set")) {
			char types[] = "string,u32,hex,empty";
			answers[i] = pick_list("Device Tree Property Type", types, ",", NULL);
		} else if (i == 3 && !strcmp(item->tag, "dt-set") && !strcmp(answers[2], "empty")) {
			count = 3;
			break;
		} else
			answers[i] = input(item->title, item->prompt[i], item->secret == i + 1);
		if (!answers[i])
			goto out;
		if (!*answers[i] && i < count - item->optional)
			goto out;
	}
	if (!strcmp(item->tag, "mount-add")) {
		if (!*answers[2] && *answers[3]) {
			free(answers[2]);
			if (!(answers[2] = strdup("auto")))
				goto out;
		}
		while (count > 2 && !*answers[count - 1])
			count--;
	}
	for (i = 0; i < count; i++) {
		if (item->split == i + 1) {
			char *save;

			for (char *p = strtok_r(answers[i], " \t", &save); p && argc + 1 < ARRAY(args);
			     p = strtok_r(NULL, " \t", &save))
				args[argc++] = p;
		} else
			args[argc++] = answers[i];
	}
	if (item->mode == CONFIRM && !confirm(item->title))
		goto out;
	if (item->mode == SHOW)
		show(item->title, argc, args);
	else {
#ifdef ESP32_CONFIG_WITH_DIALOG
		if (fullscreen && item->mode == PASSWORD)
			endwin();
#endif
		status = execute(argc, args);
#ifdef ESP32_CONFIG_WITH_DIALOG
		if (fullscreen && item->mode == PASSWORD)
			refresh();
#endif
		message(item->title, status ? "Could not complete operation." :
			!strcmp(item->tag, "hostname") ? "Hostname saved." : "Settings updated.");
	}
out:
	for (i = 0; i < ARRAY(answers); i++)
		free(answers[i]);
}

static bool visible(const struct item *item, int soc)
{
	if (!strncmp(item->tag, "radio-", 6))
		return soc == 31;
	if (!strcmp(item->tag, "usb"))
		return soc == 31 && config_usb_feature("usb_gadget");
	if (!strcmp(item->tag, "usb-serial"))
		return config_usb_feature("usb_acm");
	if (!strcmp(item->tag, "usb-network"))
		return config_usb_feature("usb_ecm");
	if (!strcmp(item->tag, "performance"))
		return soc == 4;
	return true;
}

static void display(unsigned page)
{
	const struct section *source = &sections[page];
	struct item *entries = calloc(source->count, sizeof(*entries));
	struct section menu = {source->title, entries, 0};
	int soc = config_soc();

	if (!entries)
		return;
	for (size_t i = 0; i < source->count; i++)
		if (visible(&source->items[i], soc))
			entries[menu.count++] = source->items[i];
	for (;;) {
		int index = menu.count ? choice(&menu) : -1;

		if (index < 0)
			break;
		if (!page)
			display((unsigned)index + 1);
		else if (page == 2 && !strcmp(entries[index].tag, "usb"))
			display(6);
		else if (page == 2 && !strcmp(entries[index].tag, "ov-edit"))
			overlay_edit();
		else if (page == 5 && !strcmp(entries[index].tag, "performance"))
			performance_menu();
		else
			perform(&entries[index]);
	}
	free(entries);
}

int config_menu(const char *section)
{
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		return config_error("A terminal is required for menu mode.");
#ifdef ESP32_CONFIG_WITH_DIALOG
	const char *term = getenv("TERM");

	int error = 0;

	fullscreen = term && *term && strcmp(term, "dumb") &&
		setupterm(NULL, STDOUT_FILENO, &error) == OK && error == 1;
	if (fullscreen) {
		del_curterm(cur_term);
		init_dialog(stdin, stdout);
		dialog_vars.ascii_lines = true;
		dialog_vars.default_button = -1;
		dialog_state.use_shadow = false;
	}
#endif
	display(!strcmp(section, "interfaces") ? 2 : !strcmp(section, "usb") ? 6 : 0);
#ifdef ESP32_CONFIG_WITH_DIALOG
	if (fullscreen) {
		dlg_clr_result();
		end_dialog();
	}
#endif
	return 0;
}
