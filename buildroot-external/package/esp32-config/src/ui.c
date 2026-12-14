// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
#include "settings.h"
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include <dialog.h>
#include <term.h>
#undef lines
#undef columns

#define ARRAY(a) (sizeof(a) / sizeof((a)[0]))

static bool fullscreen;

struct menu_entry {
	const char *tag;
	const char *label;
};

/* ---------- Key / Terminal Setup ---------- */

static void init_keys(void)
{
	/*
	 * 100 ms allows multi-byte escape sequences over 115200 baud serial
	 * links to arrive intact while keeping bare Esc responsive.
	 */
	set_escdelay(100);

	/*
	 * Register both CSI (\x1b[...) and SS3 (\x1bO...) cursor/navigation
	 * sequences unconditionally so arrow keys work across vt100, vt102,
	 * xterm, xterm-256color, linux, screen, and serial terminals regardless
	 * of which set the active terminfo entry defines.
	 */
	define_key("\x1b[A", KEY_UP);
	define_key("\x1b[B", KEY_DOWN);
	define_key("\x1b[C", KEY_RIGHT);
	define_key("\x1b[D", KEY_LEFT);
	define_key("\x1bOA", KEY_UP);
	define_key("\x1bOB", KEY_DOWN);
	define_key("\x1bOC", KEY_RIGHT);
	define_key("\x1bOD", KEY_LEFT);
	define_key("\x1b[H", KEY_HOME);
	define_key("\x1b[F", KEY_END);
	define_key("\x1bOH", KEY_HOME);
	define_key("\x1bOF", KEY_END);
	define_key("\x1b[1~", KEY_HOME);
	define_key("\x1b[4~", KEY_END);
	define_key("\x1b[7~", KEY_HOME);
	define_key("\x1b[8~", KEY_END);
	define_key("\x1b[5~", KEY_PPAGE);
	define_key("\x1b[6~", KEY_NPAGE);
	define_key("\x1b[3~", KEY_DC);
}

static void probe_serial_winsize(void)
{
	struct termios old, raw;
	struct winsize ws;
	char buf[64];
	size_t len = 0;

	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		return;
	if (tcgetattr(STDIN_FILENO, &old) != 0)
		return;
	raw = old;
	raw.c_lflag &= ~(ICANON | ECHO);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0)
		return;

	/* Save cursor, jump to bottom-right, request CPR, restore cursor */
	if (write(STDOUT_FILENO, "\x1b""7\x1b[999;999H\x1b[6n\x1b""8", 18) > 0) {
		while (len + 1 < sizeof(buf)) {
			struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
			int rc = poll(&pfd, 1, len ? 40 : 150);

			if (rc <= 0)
				break;
			ssize_t n = read(STDIN_FILENO, buf + len, sizeof(buf) - 1 - len);
			if (n <= 0)
				break;
			len += (size_t)n;
			buf[len] = '\0';
			if (strchr(buf, 'R'))
				break;
		}
	}
	tcsetattr(STDIN_FILENO, TCSANOW, &old);

	buf[len] = '\0';
	char *esc = strstr(buf, "\x1b[");
	if (esc) {
		int rows = 0, cols = 0;
		if (sscanf(esc + 2, "%d;%dR", &rows, &cols) == 2 &&
		    rows >= 10 && rows <= 500 && cols >= 20 && cols <= 500) {
			memset(&ws, 0, sizeof(ws));
			ws.ws_row = (unsigned short)rows;
			ws.ws_col = (unsigned short)cols;
			ioctl(STDIN_FILENO, TIOCSWINSZ, &ws);
		}
	}
}

static int panel_h(void)
{
	return LINES > 4 ? LINES - 2 : LINES;
}

static int panel_w(void)
{
	return COLS > 4 ? COLS - 2 : COLS;
}

static char saved_printk[64];
static bool printk_silenced;

static void console_quiet_restore(void)
{
	if (!printk_silenced)
		return;
	int fd = open("/proc/sys/kernel/printk", O_WRONLY);
	if (fd >= 0) {
		if (write(fd, saved_printk, strlen(saved_printk)) < 0)
			;
		close(fd);
	}
	printk_silenced = false;
}

static void console_quiet_enter(void)
{
	if (*config_root() || printk_silenced)
		return;
	int fd = open("/proc/sys/kernel/printk", O_RDONLY);
	if (fd < 0)
		return;
	ssize_t n = read(fd, saved_printk, sizeof(saved_printk) - 1);
	close(fd);
	if (n <= 0)
		return;
	saved_printk[n] = '\0';
	fd = open("/proc/sys/kernel/printk", O_WRONLY);
	if (fd < 0)
		return;
	if (write(fd, "1\n", 2) == 2) {
		printk_silenced = true;
		atexit(console_quiet_restore);
	}
	close(fd);
}

static void clear_bg(void)
{
	if (!fullscreen)
		return;
	clearok(curscr, TRUE);
	dlg_clear();
	dlg_put_backtitle();
}

/* ---------- Live State Helpers ---------- */

static bool has_wifi(void)
{
	if (config_soc() == 31)
		return true;
	char *path = config_path(config_root(), "/sys/class/net/wlan0");
	bool ok = path && !access(path, F_OK);

	free(path);
	return ok;
}

static void read_hostname(char *buf, size_t cap)
{
	char *path = config_path(config_root(), "/persist/etc/hostname");
	char *text = config_read(path, 128);

	buf[0] = '\0';
	if (text) {
		char *line = strtok(text, "\r\n");
		if (line && *line)
			snprintf(buf, cap, "%s", line);
	}
	free(text);
	free(path);
	if (!buf[0] && !*config_root()) {
		if (!gethostname(buf, cap))
			buf[cap - 1] = '\0';
		else
			buf[0] = '\0';
	}
	if (!buf[0])
		snprintf(buf, cap, "esp32");
}

static void read_radio_mode(char *buf, size_t cap)
{
	char *path = config_path(config_root(), "/etc/modprobe.d/esp32s31-radio.conf");
	char *text = config_read(path, 512);
	char *save = NULL;
	bool disabled = false;

	snprintf(buf, cap, "combo");
	if (text) {
		for (char *line = strtok_r(text, "\r\n", &save); line;
		     line = strtok_r(NULL, "\r\n", &save)) {
			line += strspn(line, " \t");
			if (!*line || *line == '#')
				continue;
			if (!strncmp(line, "blacklist", 9) &&
			    (line[9] == ' ' || line[9] == '\t') &&
			    strstr(line + 10, "esp32s31_radio")) {
				disabled = true;
				break;
			}
			char *p = strstr(line, "mode=");
			if (p) {
				p += 5;
				size_t n = strcspn(p, " \t\r\n");
				if (n == 2 && !strncmp(p, "bt", 2))
					snprintf(buf, cap, "bluetooth");
				else if ((n == 3 && !strncmp(p, "off", 3)) ||
					 (n == 8 && !strncmp(p, "disabled", 8)))
					disabled = true;
				else if (n > 0 && n < cap) {
					memcpy(buf, p, n);
					buf[n] = '\0';
				}
			}
		}
	}
	if (disabled)
		snprintf(buf, cap, "off");
	else if (!*config_root() &&
		 access("/sys/bus/platform/drivers/esp32s31-radio", F_OK) == 0 &&
		 access("/sys/bus/platform/drivers/esp32s31-radio/soc:radio", F_OK) != 0) {
		size_t len = strlen(buf);
		if (len + 10 < cap)
			snprintf(buf + len, cap - len, ", stopped");
	}
	free(text);
	free(path);
}

static void read_usb_role(char *buf, size_t cap)
{
	char *run_path = config_path(config_run(), "/usb.mode");
	char *text = config_read(run_path, 64);

	buf[0] = '\0';
	if (text) {
		text[strcspn(text, "\r\n")] = '\0';
		if (*text)
			snprintf(buf, cap, "%s", text);
	}
	free(text);
	free(run_path);
	if (buf[0])
		return;

	const char *override = getenv("ESP32_CONFIG_USB_CONF");
	char *conf = override ? strdup(override) : config_path(config_root(), "/etc/default/s31-usb");

	text = config_read(conf, 512);
	snprintf(buf, cap, "host");
	if (text) {
		char *save = NULL;
		for (char *line = strtok_r(text, "\r\n", &save); line;
		     line = strtok_r(NULL, "\r\n", &save)) {
			line += strspn(line, " \t");
			if (!strncmp(line, "MODE=", 5)) {
				char *v = line + 5;
				size_t n = strlen(v);
				while (n && isspace((unsigned char)v[n - 1]))
					v[--n] = '\0';
				if (n >= 2 && (*v == '"' || *v == '\'') && *v == v[n - 1]) {
					v[n - 1] = '\0';
					v++;
					n -= 2;
				}
				if (n > 0 && n < cap)
					snprintf(buf, cap, "%s", v);
			}
		}
	}
	free(text);
	free(conf);
}

static bool read_service_enabled(const char *relpath)
{
	char *path = config_path(config_root(), relpath);
	char *text = config_read(path, 512);
	bool enabled = false;

	if (text) {
		char *save = NULL;
		for (char *line = strtok_r(text, "\r\n", &save); line;
		     line = strtok_r(NULL, "\r\n", &save)) {
			line += strspn(line, " \t");
			if (!strncmp(line, "ENABLED=", 8)) {
				const char *v = line + 8;
				enabled = (*v == '1' && (!v[1] || isspace((unsigned char)v[1])));
			}
		}
	}
	free(text);
	free(path);
	return enabled;
}

static void read_timezone(char *buf, size_t cap)
{
	char *path = config_path(config_root(), "/persist/etc/timezone");
	char *text = config_read(path, 128);

	snprintf(buf, cap, "UTC");
	if (text) {
		char *line = strtok(text, "\r\n");
		if (line && *line)
			snprintf(buf, cap, "%s", line);
	}
	free(text);
	free(path);
}

/* ---------- UI Primitives ---------- */

static char *input_box(const char *title, const char *prompt, bool secret)
{
	if (fullscreen) {
		clear_bg();
		dlg_clr_result();
		return dialog_inputbox(title, prompt, panel_h(), panel_w(), "", secret) == DLG_EXIT_OK &&
		       dialog_vars.input_result ? strdup(dialog_vars.input_result) : NULL;
	}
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

static int menu_pick(const char *title, const char *subtitle,
		     const struct menu_entry *entries, size_t count)
{
	if (!count)
		return -1;
	if (fullscreen) {
		char **items = calloc(2 * count, sizeof(*items));
		int n = -1, ph = panel_h(), pw = panel_w();
		int mh = ph > 10 ? ph - 8 : 3;

		if (!items)
			return -1;
		for (size_t i = 0; i < count; i++) {
			items[i * 2] = (char *)entries[i].tag;
			items[i * 2 + 1] = (char *)entries[i].label;
		}
		clear_bg();
		dlg_clr_result();
		if (dialog_menu(title, subtitle ? subtitle : "Select an option",
				ph, pw, mh, (int)count, items) == DLG_EXIT_OK &&
		    dialog_vars.input_result) {
			for (size_t i = 0; i < count; i++) {
				if (!strcmp(entries[i].tag, dialog_vars.input_result)) {
					n = (int)i;
					break;
				}
			}
		}
		free(items);
		return n;
	}
	printf("\n%s\n", title);
	for (size_t i = 0; i < count; i++) {
		if (entries[i].label && *entries[i].label &&
		    strcmp(entries[i].tag, entries[i].label))
			printf("%zu) %s - %s\n", i + 1, entries[i].tag, entries[i].label);
		else
			printf("%zu) %s\n", i + 1, entries[i].label ? entries[i].label : entries[i].tag);
	}
	puts("0) Back");
	char *text = input_box(title, "Choice", false), *end;
	long n = text ? strtol(text, &end, 10) : 0;
	bool ok = text && !*end && n >= 1 && (size_t)n <= count;

	free(text);
	return ok ? (int)n - 1 : -1;
}

static void message_box(const char *title, const char *text)
{
	if (fullscreen) {
		clear_bg();
		dialog_msgbox(title, text, panel_h(), panel_w(), 1);
		return;
	}
	printf("%s: %s\n", title, text);
}

static void info_box(const char *title, const char *text)
{
	if (fullscreen) {
		clear_bg();
		dialog_msgbox(title, text, panel_h(), panel_w(), 0);
		return;
	}
	printf("%s: %s\n", title, text);
	fflush(stdout);
}

static bool confirm_box(const char *title, const char *prompt, bool default_no)
{
	if (fullscreen) {
		int status;

		clear_bg();
		dialog_vars.defaultno = default_no;
		status = dialog_yesno(title, prompt ? prompt : "Continue?", panel_h(), panel_w());
		dialog_vars.defaultno = false;
		return status == DLG_EXIT_OK;
	}
	char full[300];
	snprintf(full, sizeof(full), "%s %s", prompt ? prompt : "Continue?",
		 default_no ? "[y/N]" : "[Y/n]");
	char *text = input_box(title, full, false);
	bool okay = false;

	if (text) {
		if (!*text)
			okay = !default_no;
		else
			okay = !strcmp(text, "y") || !strcmp(text, "Y") ||
			       !strcmp(text, "yes") || !strcmp(text, "YES");
		free(text);
	}
	return okay;
}

/* ---------- Command Execution ---------- */

static int execute(int argc, char **args)
{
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

static void show_cmd(const char *title, int argc, char **argv)
{
	if (fullscreen) {
		FILE *tmp = tmpfile();
		int fd_out = dup(STDOUT_FILENO);
		int fd_err = dup(STDERR_FILENO);

		if (tmp && fd_out >= 0 && fd_err >= 0 && !fflush(stdout) && !fflush(stderr) &&
		    dup2(fileno(tmp), STDOUT_FILENO) >= 0 &&
		    dup2(fileno(tmp), STDERR_FILENO) >= 0) {
			char path[64];

			(void)execute(argc, argv);
			fflush(stdout);
			fflush(stderr);
			if (dup2(fd_out, STDOUT_FILENO) >= 0 && dup2(fd_err, STDERR_FILENO) >= 0) {
				snprintf(path, sizeof(path), "/proc/self/fd/%d", fileno(tmp));
				clear_bg();
				dialog_textbox(title, path, panel_h(), panel_w());
			}
		}
		if (fd_out >= 0)
			close(fd_out);
		if (fd_err >= 0)
			close(fd_err);
		if (tmp)
			fclose(tmp);
		return;
	}
	printf("\n%s\n", title);
	(void)execute(argc, argv);
}

static char *capture_cmd(int argc, char **argv)
{
	FILE *file = tmpfile();
	int saved_out = fflush(stdout) ? -1 : dup(STDOUT_FILENO);
	int saved_err = fflush(stderr) ? -1 : dup(STDERR_FILENO);
	int devnull = fullscreen ? open("/dev/null", O_WRONLY) : -1;
	char *buffer = NULL;

	if (file && saved_out >= 0 && dup2(fileno(file), STDOUT_FILENO) >= 0) {
		if (devnull >= 0 && saved_err >= 0)
			dup2(devnull, STDERR_FILENO);
		int result = execute(argc, argv);
		int flushed = fflush(stdout);
		int restored = dup2(saved_out, STDOUT_FILENO);
		if (devnull >= 0 && saved_err >= 0)
			dup2(saved_err, STDERR_FILENO);
		long bytes;

		if (!result && !flushed && restored >= 0 && !fseek(file, 0, SEEK_END) &&
		    (bytes = ftell(file)) >= 0 && bytes <= 131072 && !fseek(file, 0, SEEK_SET) &&
		    (buffer = malloc((size_t)bytes + 1))) {
			if (fread(buffer, 1, (size_t)bytes, file) != (size_t)bytes) {
				free(buffer);
				buffer = NULL;
			} else {
				buffer[bytes] = '\0';
			}
		}
	}
	if (devnull >= 0)
		close(devnull);
	if (saved_out >= 0)
		close(saved_out);
	if (saved_err >= 0)
		close(saved_err);
	if (file)
		fclose(file);
	return buffer;
}

static int run_cmd_msg(const char *title, int argc, char **argv, const char *ok_msg)
{
	int status = 1;
	char errbuf[256] = "";

	if (fullscreen) {
		FILE *tmp = tmpfile();
		int saved_out = fflush(stdout) ? -1 : dup(STDOUT_FILENO);
		int saved_err = fflush(stderr) ? -1 : dup(STDERR_FILENO);

		if (tmp && saved_out >= 0 && saved_err >= 0 &&
		    dup2(fileno(tmp), STDOUT_FILENO) >= 0 &&
		    dup2(fileno(tmp), STDERR_FILENO) >= 0) {
			status = execute(argc, argv);
			fflush(stdout);
			fflush(stderr);
			dup2(saved_out, STDOUT_FILENO);
			dup2(saved_err, STDERR_FILENO);
			if (status && !fseek(tmp, 0, SEEK_SET)) {
				char line[256];
				while (fgets(line, sizeof(line), tmp)) {
					line[strcspn(line, "\r\n")] = '\0';
					if (*line) {
						snprintf(errbuf, sizeof(errbuf), "%s", line);
						break;
					}
				}
			}
		}
		if (saved_out >= 0)
			close(saved_out);
		if (saved_err >= 0)
			close(saved_err);
		if (tmp)
			fclose(tmp);
	} else {
		status = execute(argc, argv);
	}

	if (status)
		message_box(title, *errbuf ? errbuf : "Could not complete operation.");
	else if (ok_msg)
		message_box(title, ok_msg);
	return status;
}

/* ---------- Generic Pickers ---------- */

static char *pick_list(const char *title, char *lines, const char *delim, const char *manual)
{
	struct menu_entry *entries = calloc(129, sizeof(*entries));
	size_t count = 0;
	char *save = NULL, *selected = NULL;
	int i;

	if (!entries)
		return NULL;
	for (char *row = lines ? strtok_r(lines, delim, &save) : NULL;
	     row && count < 128; row = strtok_r(NULL, delim, &save)) {
		entries[count].tag = row;
		entries[count].label = row;
		count++;
	}
	if (manual) {
		entries[count].tag = "__manual__";
		entries[count].label = manual;
		count++;
	}
	i = count ? menu_pick(title, "Choose an item", entries, count) : -1;
	if (i >= 0) {
		selected = manual && !strcmp(entries[i].tag, "__manual__") ?
			input_box(title, manual, false) : strdup(entries[i].tag);
	}
	free(entries);
	return selected;
}

static char *directory_menu(const char *title, const char *path, const char *manual, bool timezone)
{
	struct dirent **entries = NULL;
	int count = scandir(path, &entries, NULL, alphasort);
	char *items = NULL, *result = NULL;
	size_t size = 0;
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

/* ---------- 1. Network & Wireless ---------- */

static void wifi_flow(void)
{
	for (;;) {
		char *scan_args[] = {"wifi-scan", NULL};
		struct menu_entry entries[68];
		char *labels[64] = {NULL};
		size_t count = 0, label_count = 0;
		char *data = NULL, *walk = NULL;

		info_box("Wi-Fi", "Scanning for nearby Wi-Fi networks...");
		data = capture_cmd(1, scan_args);

		for (char *row = data ? strtok_r(data, "\n", &walk) : NULL;
		     row && count < 64; row = strtok_r(NULL, "\n", &walk)) {
			char *p = row;
			char *ssid = strsep(&p, "\t");
			char *sig = strsep(&p, "\t");
			char *sec = p;

			if (!ssid || !*ssid)
				continue;
			char *lbl = NULL;
			if (sig && sec && *sec) {
				if (asprintf(&lbl, "%s (%s)", sig, sec) < 0)
					lbl = NULL;
			} else if (sig && *sig) {
				lbl = strdup(sig);
			}
			entries[count].tag = ssid;
			entries[count].label = lbl ? lbl : "";
			if (lbl)
				labels[label_count++] = lbl;
			count++;
		}
		entries[count++] = (struct menu_entry) {"__rescan__", "Rescan"};
		entries[count++] = (struct menu_entry) {"__manual__", "Enter SSID manually"};

		int pick = menu_pick("Wi-Fi",
				     count > 2 ? "Select a network" : "No networks found",
				     entries, count);
		char *ssid = NULL;
		bool rescan = false;

		if (pick >= 0) {
			if (!strcmp(entries[pick].tag, "__rescan__"))
				rescan = true;
			else if (!strcmp(entries[pick].tag, "__manual__"))
				ssid = input_box("Wi-Fi", "Enter SSID", false);
			else
				ssid = strdup(entries[pick].tag);
		}
		for (size_t j = 0; j < label_count; j++)
			free(labels[j]);
		free(data);

		if (rescan)
			continue;
		if (pick < 0)
			return;
		if (!ssid || !*ssid) {
			free(ssid);
			continue;
		}
		char *pass = input_box("Wi-Fi", "Passphrase (leave blank for open network)", true);
		if (!pass) {
			free(ssid);
			continue;
		}
		if (*pass) {
			char *args[] = {"nonint", "do_wifi", ssid, pass, NULL};
			run_cmd_msg("Wi-Fi", 4, args, "Wi-Fi settings saved and networking restarted.");
		} else {
			char *args[] = {"nonint", "do_wifi", ssid, NULL};
			run_cmd_msg("Wi-Fi", 3, args, "Open Wi-Fi settings saved and networking restarted.");
		}
		free(pass);
		free(ssid);
		return;
	}
}

static char *choose_interface(void)
{
	const char *source = getenv("ESP32_CONFIG_SYS_DIR");
	char *sys = source ? strdup(source) : config_path(config_root(), "/sys");
	char *path = sys ? config_path(sys, "/class/net") : NULL;
	char *result = path ? directory_menu("Network Interface", path,
					     "Enter interface manually", false) : NULL;

	free(sys);
	free(path);
	return result;
}

static void wired_flow(void)
{
	char *iface = choose_interface();

	if (!iface || !*iface) {
		free(iface);
		return;
	}
	static const struct menu_entry modes[] = {
		{"dhcp", "DHCP (automatic IPv4)"},
		{"static", "Static IPv4"},
	};
	int mode = menu_pick("Wired / IP Settings", iface, modes, ARRAY(modes));

	if (mode == 0) {
		char *args[] = {"nonint", "do_network_dhcp", iface, NULL};
		run_cmd_msg("Wired / IP Settings", 3, args,
			    "DHCP configured and networking restarted.");
	} else if (mode == 1) {
		char *ip = input_box("Static IPv4", "IPv4 address", false);
		char *mask = ip && *ip ? input_box("Static IPv4", "Netmask (e.g. 255.255.255.0)", false) : NULL;
		char *gw = mask && *mask ? input_box("Static IPv4", "Gateway (optional, blank for none)", false) : NULL;
		char *dns = gw ? input_box("Static IPv4", "DNS servers (optional, space-separated)", false) : NULL;

		if (ip && *ip && mask && *mask && gw && dns) {
			char *args[8] = {"nonint", "do_network_static", iface, ip, mask, NULL, NULL, NULL};
			int argc = 5;

			if (*gw || *dns)
				args[argc++] = *gw ? gw : "-";
			if (*dns)
				args[argc++] = dns;
			run_cmd_msg("Static IPv4", argc, args,
				    "Static IPv4 saved and networking restarted.");
		}
		free(dns);
		free(gw);
		free(mask);
		free(ip);
	}
	free(iface);
}

static void radio_flow(void)
{
	static const struct menu_entry items[] = {
		{"combo", "Wi-Fi + Bluetooth (combo)"},
		{"wifi", "Wi-Fi only"},
		{"bluetooth", "Bluetooth only"},
		{"off", "Disabled (off)"},
		{"restart", "Restart radio"},
		{"stop", "Stop radio"},
	};
	for (;;) {
		char mode[32], title[64];

		read_radio_mode(mode, sizeof(mode));
		snprintf(title, sizeof(title), "Radio Mode [%s]", mode);
		int i = menu_pick(title, "Select S31 radio mode or action", items, ARRAY(items));

		if (i < 0)
			break;
		if (i <= 3) {
			char *save_args[] = {"nonint", "do_radio", (char *)items[i].tag, NULL};
			if (!run_cmd_msg("Radio Mode", 3, save_args, NULL)) {
				char *apply_args[] = {"radio", i == 3 ? "stop" : "restart", NULL};
				run_cmd_msg("Radio Mode", 2, apply_args,
					    i == 3 ? "Radio disabled and stopped." :
						     "Radio mode saved and applied.");
			}
		} else {
			char *args[] = {"radio", (char *)items[i].tag, NULL};
			run_cmd_msg("Radio Mode", 2, args,
				    i == 4 ? "Radio restarted." : "Radio stopped.");
		}
	}
}

static void network_menu(void)
{
	int soc = config_soc();

	for (;;) {
		struct menu_entry items[3];
		size_t count = 0;
		char radio_mode[32], radio_label[64];

		if (has_wifi())
			items[count++] = (struct menu_entry) {"wifi", "Wi-Fi"};
		items[count++] = (struct menu_entry) {"wired", "Wired / IP Settings"};
		if (soc == 31) {
			read_radio_mode(radio_mode, sizeof(radio_mode));
			snprintf(radio_label, sizeof(radio_label), "Radio Mode [%s]", radio_mode);
			items[count++] = (struct menu_entry) {"radio", radio_label};
		}
		int i = menu_pick("Network & Wireless", "Choose a network setting", items, count);

		if (i < 0)
			break;
		if (!strcmp(items[i].tag, "wifi"))
			wifi_flow();
		else if (!strcmp(items[i].tag, "wired"))
			wired_flow();
		else if (!strcmp(items[i].tag, "radio"))
			radio_flow();
	}
}

/* ---------- 2. Hardware & Interfaces ---------- */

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
	char *choices = filter_managed_overlays(capture_cmd(2, list_args));
	char *name = choices ? pick_list("Peripheral Overlays", choices, "\n", NULL) : NULL;
	char *read_args[] = {"overlay", "describe", name, NULL};
	char *metadata = name ? capture_cmd(3, read_args) : NULL;
	char *table = metadata ? strdup(metadata) : NULL;
	char *walk = NULL;
	struct overlay_field *fields = calloc(128, sizeof(*fields));
	struct menu_entry *entries = calloc(130, sizeof(*entries));
	size_t count = 0;
	bool active = false, saved = false, unknown = false, known = false, enabled;
	const char *claims = "-", *resources = "-";

	free(choices);
	if (!fields || !entries || !table) {
		if (name)
			message_box(name, "Could not read peripheral metadata.");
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
		message_box(name, "The overlay manager is unavailable; no changes were made.");
		goto out;
	}
	enabled = active || saved;
	for (;;) {
		char title[240], state[80];
		size_t n = 0;
		int map[130], i;

		snprintf(title, sizeof(title), "%s | live: %s | boot: %s | GPIO: %.36s | res: %.36s",
			 name, active ? "ON" : "OFF", saved ? "ON" : "OFF", claims, resources);
		snprintf(state, sizeof(state), "Enable [%s]", enabled ? "ON" : "OFF");
		map[n] = -1;
		entries[n++] = (struct menu_entry) {"enable", state};
		if (enabled && (!active || known)) {
			for (size_t j = 0; j < count; j++) {
				struct overlay_field *f = &fields[j];

				free(f->label);
				if (asprintf(&f->label, "%s: %s%s", f->key, f->value,
					     f->editable ? "" : " (fixed)") < 0) {
					f->label = NULL;
					goto out;
				}
				map[n] = (int)j;
				entries[n++] = (struct menu_entry) {f->key, f->label};
			}
		}
		map[n] = -2;
		entries[n++] = (struct menu_entry) {"save", "Save and apply"};
		i = menu_pick(name, title, entries, n);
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
				message_box(name, "Disable the overlay first because its current GPIO values are unavailable.");
				continue;
			}
			if (!confirm_box(name, enabled ? "Save and apply this overlay?" : "Remove this overlay?", true))
				continue;
			latest = capture_cmd(3, read_args);
			if (!latest || strcmp(latest, metadata)) {
				free(latest);
				message_box(name, "The overlay state changed while this page was open. Reopen it before saving.");
				break;
			}
			free(latest);
			if (!enabled && !active && !saved)
				break;
			if (enabled) {
				for (size_t j = 0; j < count; j++) {
					const struct overlay_field *f = &fields[j];

					if (!f->editable)
						continue;
					if (asprintf(&args[argc], "%s=%s", f->key, f->value) < 0)
						goto release_args;
					argc++;
				}
			}
			status = run_cmd_msg(name, argc, args, "Overlay settings applied.");
release_args:
			while (argc > 3)
				free(args[--argc]);
			if (!status)
				break;
		} else {
			struct overlay_field *f = &fields[map[i]];
			char *values = f->editable && !f->route ? strdup(f->options) : NULL;
			char *value;

			if (!f->editable)
				continue;
			value = f->route ? input_box(f->key, "GPIO number", false) :
				pick_list(f->key, values, ",", NULL);
			free(values);
			if (!value || !*value) {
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
	free(fields);
	free(entries);
	free(table);
	free(metadata);
	free(name);
}

static void overlays_menu(void)
{
	static const struct menu_entry items[] = {
		{"configure", "Configure overlay"},
		{"status", "Show active & saved status"},
	};
	for (;;) {
		int i = menu_pick("Peripheral Overlays", "Choose an overlay action", items, ARRAY(items));

		if (i < 0)
			break;
		if (i == 0)
			overlay_edit();
		else {
			char *args[] = {"overlay", "status", NULL};
			show_cmd("Overlay Status", 2, args);
		}
	}
}

static void usb_menu(void)
{
	for (;;) {
		struct menu_entry items[5];
		size_t count = 0;
		char role[32], title[64];

		read_usb_role(role, sizeof(role));
		snprintf(title, sizeof(title), "USB Role [%s]", role);
		items[count++] = (struct menu_entry) {"host", "Host"};
		if (config_usb_feature("usb_acm"))
			items[count++] = (struct menu_entry) {"serial", "Serial gadget"};
		if (config_usb_feature("usb_ecm"))
			items[count++] = (struct menu_entry) {"network", "Network gadget"};
		items[count++] = (struct menu_entry) {"stop", "Stop gadget"};
		items[count++] = (struct menu_entry) {"status", "Show status"};

		int i = menu_pick(title, "Choose USB OTG role or action", items, count);
		if (i < 0)
			break;
		const char *tag = items[i].tag;

		if (!strcmp(tag, "status")) {
			char *args[] = {"usb", "status", NULL};
			show_cmd("USB Status", 2, args);
		} else if (!strcmp(tag, "stop")) {
			if (confirm_box("Stop USB Gadget", "Stop active USB gadget?", true)) {
				char *args[] = {"usb", "stop", NULL};
				run_cmd_msg("USB Role", 2, args, "USB gadget stopped.");
			}
		} else {
			char *cfg[] = {"usb", "configure", (char *)tag, NULL};
			if (!run_cmd_msg("USB Role", 3, cfg, NULL)) {
				if (confirm_box("USB Role", "Apply now? (disconnects USB OTG)", true)) {
					char *app[] = {"usb", "apply", NULL};
					run_cmd_msg("USB Role", 2, app, "USB role applied.");
				} else {
					message_box("USB Role", "USB role saved for next boot.");
				}
			}
		}
	}
}

static char *pick_dt_node(void)
{
	char *args[] = {"dt", "nodes", NULL};
	char *nodes = capture_cmd(2, args);
	char *path = nodes && *nodes ?
		pick_list("Device Tree Nodes", nodes, "\n", "Enter custom DT node path") :
		input_box("Node Path", "Enter full DT node path (e.g. /chosen)", false);

	free(nodes);
	return path;
}

static void dt_menu(void)
{
	static const struct menu_entry items[] = {
		{"nodes", "List nodes"},
		{"properties", "List properties"},
		{"get", "Read property"},
		{"save", "Stage property edit"},
		{"discard", "Discard staged changes"},
	};
	for (;;) {
		int i = menu_pick("Device Tree Editor", "Choose a device tree action", items, ARRAY(items));

		if (i < 0)
			break;
		if (i == 0) {
			char *args[] = {"dt", "nodes", NULL};
			show_cmd("Device Tree Nodes", 2, args);
		} else if (i == 1) {
			char *node = pick_dt_node();
			if (node && *node) {
				char *args[] = {"dt", "properties", node, NULL};
				show_cmd("Node Properties", 3, args);
			}
			free(node);
		} else if (i == 2) {
			char *node = pick_dt_node();
			char *prop = node && *node ? input_box("Read Property", "Property name", false) : NULL;
			if (node && *node && prop && *prop) {
				char *args[] = {"dt", "get", node, prop, NULL};
				show_cmd("Property Value", 4, args);
			}
			free(prop);
			free(node);
		} else if (i == 3) {
			char *node = pick_dt_node();
			char *prop = node && *node ? input_box("Stage Property Edit", "Property name", false) : NULL;
			char types[] = "string,u32,hex,empty";
			char *type = prop && *prop ? pick_list("Property Type", types, ",", NULL) : NULL;
			char *val = NULL;

			if (type && strcmp(type, "empty"))
				val = input_box("Stage Property Edit", "Property value", false);
			if (node && *node && prop && *prop && type &&
			    (!strcmp(type, "empty") || (val && *val))) {
				if (!strcmp(type, "empty")) {
					char *args[] = {"dt", "save", node, prop, type, NULL};
					run_cmd_msg("Device Tree Editor", 5, args, "Property edit staged.");
				} else {
					char *args[] = {"dt", "save", node, prop, type, val, NULL};
					run_cmd_msg("Device Tree Editor", 6, args, "Property edit staged.");
				}
			}
			free(val);
			free(type);
			free(prop);
			free(node);
		} else if (i == 4) {
			if (confirm_box("Device Tree Editor", "Discard all staged device tree changes?", true)) {
				char *args[] = {"dt", "discard", NULL};
				run_cmd_msg("Device Tree Editor", 2, args, "Staged device tree changes discarded.");
			}
		}
	}
}

static void hardware_menu(void)
{
	int soc = config_soc();

	for (;;) {
		struct menu_entry items[3];
		size_t count = 0;
		char usb_role[32], usb_label[64];

		items[count++] = (struct menu_entry) {"overlays", "Peripheral Overlays"};
		if (soc == 31 && config_usb_feature("usb_gadget")) {
			read_usb_role(usb_role, sizeof(usb_role));
			snprintf(usb_label, sizeof(usb_label), "USB Role [%s]", usb_role);
			items[count++] = (struct menu_entry) {"usb", usb_label};
		}
		items[count++] = (struct menu_entry) {"dt", "Device Tree Editor"};

		int i = menu_pick("Hardware & Interfaces", "Choose a hardware setting", items, count);
		if (i < 0)
			break;
		if (!strcmp(items[i].tag, "overlays"))
			overlays_menu();
		else if (!strcmp(items[i].tag, "usb"))
			usb_menu();
		else if (!strcmp(items[i].tag, "dt"))
			dt_menu();
	}
}

/* ---------- 3. System & Time ---------- */

static void hostname_flow(void)
{
	char *name = input_box("Hostname", "Enter new hostname", false);

	if (name && *name) {
		char *args[] = {"nonint", "do_hostname", name, NULL};
		run_cmd_msg("Hostname", 3, args, "Hostname saved and applied.");
	}
	free(name);
}

static void password_flow(void)
{
	char *args[] = {"password", NULL};
	int status;

	if (fullscreen)
		endwin();
	status = execute(1, args);
	if (fullscreen) {
		clearok(curscr, TRUE);
		refresh();
	}
	message_box("Root Password", status ? "Password change failed." : "Root password updated.");
}

static void startup_menu(void)
{
	for (;;) {
		bool enabled = read_service_enabled("/etc/default/userapp");
		char toggle_label[64];

		snprintf(toggle_label, sizeof(toggle_label),
			 "Enable/Disable at boot [%s]", enabled ? "ON" : "OFF");
		struct menu_entry items[] = {
			{"set", "Set boot command"},
			{"toggle", toggle_label},
			{"restart", "Restart now"},
			{"stop", "Stop now"},
		};
		int i = menu_pick("Startup Command", "Configure user startup command", items, ARRAY(items));

		if (i < 0)
			break;
		if (i == 0) {
			char *cmd = input_box("Startup Command", "Command to run at boot", false);
			if (cmd && *cmd) {
				char *args[] = {"nonint", "do_startup", "set", cmd, NULL};
				run_cmd_msg("Startup Command", 4, args, "Boot command saved.");
			}
			free(cmd);
		} else if (i == 1) {
			char *args[] = {"nonint", "do_startup", enabled ? "disable" : "enable", NULL};
			run_cmd_msg("Startup Command", 3, args,
				    enabled ? "Startup command disabled." : "Startup command enabled.");
		} else if (i == 2) {
			char *args[] = {"apply", "startup", NULL};
			run_cmd_msg("Startup Command", 2, args, "Startup command restarted.");
		} else if (i == 3) {
			char *args[] = {"stop", "startup", NULL};
			run_cmd_msg("Startup Command", 2, args, "Startup command stopped.");
		}
	}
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
		item = directory_menu(depth ? "Timezone City or Region" : "Timezone Area",
				      directory, depth ? NULL : "Enter timezone manually", true);
		free(directory);
		if (!item)
			break;
		if (*item == '/' || strstr(item, "..") ||
		    item[strspn(item, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/_+-")]) {
			message_box("Timezone", "Invalid timezone name.");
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

static void time_menu(void)
{
	for (;;) {
		char tz[64], tz_label[96], ntp_label[48];
		bool ntp = read_service_enabled("/etc/default/ntpd");

		read_timezone(tz, sizeof(tz));
		snprintf(tz_label, sizeof(tz_label), "Set timezone [%s]", tz);
		snprintf(ntp_label, sizeof(ntp_label), "NTP [%s]", ntp ? "ON" : "OFF");
		struct menu_entry items[] = {
			{"tz", tz_label},
			{"ntp", ntp_label},
			{"servers", "Set NTP servers"},
			{"date", "Set date & time"},
		};
		int i = menu_pick("Timezone & Clock", "Configure timezone and time sync", items, ARRAY(items));

		if (i < 0)
			break;
		if (i == 0) {
			char *zone = choose_timezone();
			if (zone && *zone) {
				char *args[] = {"timezone", zone, NULL};
				run_cmd_msg("Timezone", 2, args, "Timezone updated.");
			}
			free(zone);
		} else if (i == 1) {
			char *args[] = {"nonint", "do_ntp", ntp ? "disable" : "enable", NULL};
			run_cmd_msg("NTP", 3, args, ntp ? "NTP disabled." : "NTP enabled.");
		} else if (i == 2) {
			char *servers = input_box("NTP Servers", "Space-separated hostnames or IPs", false);
			if (servers && *servers) {
				char *args[64] = {"nonint", "do_ntp", "servers", NULL};
				int argc = 3;
				char *save = NULL;

				for (char *p = strtok_r(servers, " \t", &save);
				     p && argc + 1 < (int)ARRAY(args);
				     p = strtok_r(NULL, " \t", &save))
					args[argc++] = p;
				args[argc] = NULL;
				if (argc > 3)
					run_cmd_msg("NTP Servers", argc, args, "NTP servers updated.");
			}
			free(servers);
		} else if (i == 3) {
			char *dt = input_box("Set Date & Time", "YYYY-MM-DD HH:MM:SS", false);
			if (dt && *dt) {
				char *args[] = {"date", dt, NULL};
				run_cmd_msg("Set Date & Time", 2, args, "System clock updated.");
			}
			free(dt);
		}
	}
}

static void system_menu(void)
{
	for (;;) {
		char host[64], host_label[96], start_label[64];
		bool startup_on = read_service_enabled("/etc/default/userapp");

		read_hostname(host, sizeof(host));
		snprintf(host_label, sizeof(host_label), "Hostname [%s]", host);
		snprintf(start_label, sizeof(start_label), "Startup Command [%s]",
			 startup_on ? "ON" : "OFF");

		struct menu_entry items[] = {
			{"hostname", host_label},
			{"password", "Root Password"},
			{"startup", start_label},
			{"time", "Timezone & Clock"},
		};
		int i = menu_pick("System & Time", "Choose a system setting", items, ARRAY(items));

		if (i < 0)
			break;
		if (i == 0)
			hostname_flow();
		else if (i == 1)
			password_flow();
		else if (i == 2)
			startup_menu();
		else if (i == 3)
			time_menu();
	}
}

/* ---------- 4. Storage & Mounts ---------- */

static void mount_add_flow(void)
{
	char *dev = input_box("Add Mount", "Device or UUID", false);
	char *point = dev && *dev ? input_box("Add Mount", "Mount point (e.g. /mnt/data)", false) : NULL;
	char *fs = point && *point ? input_box("Add Mount", "Filesystem (optional, blank for auto)", false) : NULL;
	char *opts = fs ? input_box("Add Mount", "Options (optional, blank for defaults)", false) : NULL;

	if (dev && *dev && point && *point && fs && opts) {
		char *args[7] = {"nonint", "do_fstab_add", dev, point, NULL, NULL, NULL};
		int argc = 4;

		if (*fs || *opts)
			args[argc++] = *fs ? fs : "auto";
		if (*opts)
			args[argc++] = opts;
		run_cmd_msg("Add Mount", argc, args, "Extra mount saved.");
	}
	free(opts);
	free(fs);
	free(point);
	free(dev);
}

static void mount_remove_flow(void)
{
	char *path = config_path(config_root(), "/persist/etc/fstab.extra");
	char *data = config_read(path, 65536);
	struct menu_entry entries[64];
	char *tags[64] = {NULL}, *labels[64] = {NULL};
	size_t count = 0;
	char *save = NULL;

	free(path);
	for (char *line = data ? strtok_r(data, "\r\n", &save) : NULL;
	     line && count < 64; line = strtok_r(NULL, "\r\n", &save)) {
		char *s = line + strspn(line, " \t");
		if (!*s || *s == '#')
			continue;
		char *dev = s;
		size_t dlen = strcspn(s, " \t");
		s += dlen;
		s += strspn(s, " \t");
		char *mp = s;
		size_t mlen = strcspn(s, " \t");
		if (!dlen || !mlen)
			continue;
		s += mlen;
		s += strspn(s, " \t");
		char *fs = s;
		size_t flen = strcspn(s, " \t");

		tags[count] = strndup(mp, mlen);
		if (flen) {
			if (asprintf(&labels[count], "%.*s (%.*s)", (int)dlen, dev, (int)flen, fs) < 0)
				labels[count] = NULL;
		} else {
			labels[count] = strndup(dev, dlen);
		}
		if (tags[count] && labels[count]) {
			entries[count].tag = tags[count];
			entries[count].label = labels[count];
			count++;
		} else {
			free(tags[count]);
			free(labels[count]);
			tags[count] = labels[count] = NULL;
		}
	}
	free(data);

	if (!count) {
		message_box("Remove Mount", "No saved extra mounts.");
		return;
	}
	int i = menu_pick("Remove Mount", "Select a saved mount point to remove", entries, count);
	if (i >= 0) {
		char prompt[160];
		snprintf(prompt, sizeof(prompt), "Remove saved mount %s?", entries[i].tag);
		if (confirm_box("Remove Mount", prompt, true)) {
			char *args[] = {"nonint", "do_fstab_remove", (char *)entries[i].tag, NULL};
			run_cmd_msg("Remove Mount", 3, args, "Saved mount removed.");
		}
	}
	for (size_t j = 0; j < count; j++) {
		free(tags[j]);
		free(labels[j]);
	}
}

static void storage_menu(void)
{
	static const struct menu_entry items[] = {
		{"view", "View Extra Mounts"},
		{"add", "Add Mount"},
		{"remove", "Remove Mount"},
		{"mount", "Mount All Now"},
	};
	for (;;) {
		int i = menu_pick("Storage & Mounts", "Manage extra persistent mounts", items, ARRAY(items));

		if (i < 0)
			break;
		if (i == 0) {
			char *args[] = {"fstab-list", NULL};
			show_cmd("Extra Mounts", 1, args);
		} else if (i == 1) {
			mount_add_flow();
		} else if (i == 2) {
			mount_remove_flow();
		} else if (i == 3) {
			if (confirm_box("Mount All Now", "Mount all entries from /persist/etc/fstab.extra now?", true)) {
				char *args[] = {"apply", "mounts", NULL};
				run_cmd_msg("Mount All Now", 2, args, "Extra mounts applied.");
			}
		}
	}
}

/* ---------- 5. Advanced ---------- */

static void performance_menu(void)
{
	static const char desc[] =
		"Trades per-page memory permission security for higher speed. "
		"Suitable for programs using multiple shared libraries, such as CPython.";

	for (;;) {
		bool saved = false, live = false;
		char label[96], prompt[256];
		struct menu_entry item = {"disable-page-perm", label};
		int i;

		config_perf_status(&saved, &live);
		snprintf(label, sizeof(label),
			 "Disable page permission protection [%s]",
			 saved ? "ON" : "OFF");
		if (fullscreen) {
			char *items[2] = {(char *)item.tag, (char *)item.label};

			dlg_clr_result();
			snprintf(prompt, sizeof(prompt),
				 "%s\n\nLive state: %s | Saved: %s",
				 desc, live ? "ON" : "OFF", saved ? "ON" : "OFF");
			clear_bg();
			int ph = panel_h(), pw = panel_w(), mh = ph > 14 ? ph - 12 : 3;
			i = (dialog_menu("Performance", prompt, ph, pw, mh, 1, items) == DLG_EXIT_OK &&
			     dialog_vars.input_result &&
			     !strcmp(dialog_vars.input_result, item.tag)) ? 0 : -1;
		} else {
			printf("\n%s\nLive state: %s | Saved: %s\n",
			       desc, live ? "ON" : "OFF", saved ? "ON" : "OFF");
			i = menu_pick("Performance", NULL, &item, 1);
		}
		if (i < 0)
			break;
		snprintf(prompt, sizeof(prompt),
			 "%s\n\n%s",
			 desc,
			 saved ? "Turn OFF \"Disable page permission protection\" (re-enable per-page protection)?" :
				 "Turn ON \"Disable page permission protection\"?");
		if (!confirm_box("Disable page permission protection", prompt, saved))
			continue;
		char *args[] = {"performance", saved ? "disable" : "enable", NULL};
		run_cmd_msg("Disable page permission protection", 2, args,
			    saved ? "Page permission protection enabled (option OFF)." :
				    "Page permission protection disabled (option ON).");
	}
}

static void advanced_menu(void)
{
	int soc = config_soc();

	for (;;) {
		struct menu_entry items[3];
		size_t count = 0;

		if (soc == 4)
			items[count++] = (struct menu_entry) {"performance", "Performance"};
		items[count++] = (struct menu_entry) {"status", "System Status"};
		items[count++] = (struct menu_entry) {"reboot", "Reboot"};

		int i = menu_pick("Advanced", "Choose an advanced option", items, count);
		if (i < 0)
			break;
		if (!strcmp(items[i].tag, "performance")) {
			performance_menu();
		} else if (!strcmp(items[i].tag, "status")) {
			char *args[] = {"status", NULL};
			show_cmd("System Status", 1, args);
		} else if (!strcmp(items[i].tag, "reboot")) {
			if (confirm_box("Reboot", "Sync filesystems and reboot now?", true)) {
				char *args[] = {"reboot", NULL};
				run_cmd_msg("Reboot", 1, args, NULL);
			}
		}
	}
}

/* ---------- Top-Level Menu & Entry Point ---------- */

static void main_menu(void)
{
	static const struct menu_entry items[] = {
		{"1", "Network & Wireless"},
		{"2", "Hardware & Interfaces"},
		{"3", "System & Time"},
		{"4", "Storage & Mounts"},
		{"5", "Advanced"},
	};
	for (;;) {
		int i = menu_pick("ESP32 Configuration", "Choose a category", items, ARRAY(items));

		if (i < 0)
			break;
		switch (i) {
		case 0: network_menu(); break;
		case 1: hardware_menu(); break;
		case 2: system_menu(); break;
		case 3: storage_menu(); break;
		case 4: advanced_menu(); break;
		}
	}
}

int config_menu(const char *section)
{
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		return config_error("A terminal is required for menu mode.");
	const char *term = getenv("TERM");
	int error = 0;

	fullscreen = term && *term && strcmp(term, "dumb") &&
		setupterm(NULL, STDOUT_FILENO, &error) == OK && error == 1;
	if (fullscreen) {
		del_curterm(cur_term);
		console_quiet_enter();
		probe_serial_winsize();
		dialog_state.no_mouse = true;
		init_dialog(stdin, stdout);
		init_keys();
		dialog_vars.ascii_lines = true;
		dialog_vars.default_button = -1;
		dialog_state.use_shadow = false;
	}
	if (!strcmp(section, "interfaces"))
		hardware_menu();
	else if (!strcmp(section, "usb"))
		usb_menu();
	else
		main_menu();
	if (fullscreen) {
		dlg_clear();
		refresh();
		dlg_clr_result();
		end_dialog();
		console_quiet_restore();
	}
	return 0;
}
