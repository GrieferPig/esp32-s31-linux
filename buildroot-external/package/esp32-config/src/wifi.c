// SPDX-License-Identifier: GPL-2.0-only
/* IEEE 802.11i WPA passphrase derivation (PBKDF2-HMAC-SHA1, 4096 rounds) and Wi-Fi scanning. */
#define _GNU_SOURCE
#include "settings.h"
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static uint32_t rot(uint32_t v, unsigned shift)
{
	return (v << shift) | (v >> (32 - shift));
}

static void transform(uint32_t h[5], const uint8_t block[64])
{
	uint32_t w[80], a=h[0], b=h[1], c=h[2], d=h[3], e=h[4];

	for (unsigned i = 0; i < 16; i++)
		w[i] = (uint32_t)block[4*i] << 24 | (uint32_t)block[4*i+1] << 16 |
		       (uint32_t)block[4*i+2] << 8 | block[4*i+3];
	for (unsigned i = 16; i < 80; i++)
		w[i] = rot(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
	for (unsigned i = 0; i < 80; i++) {
		uint32_t f, k, t;
		if (i < 20) {
			f = (b & c) | (~b & d); k = 0x5a827999;
		} else if (i < 40) {
			f = b ^ c ^ d; k = 0x6ed9eba1;
		} else if (i < 60) {
			f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc;
		} else {
			f = b ^ c ^ d; k = 0xca62c1d6;
		}
		t = rot(a, 5) + f + e + k + w[i];
		e = d; d = c; c = rot(b, 30); b = a; a = t;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

static void sha1(const uint8_t *message, size_t len, uint8_t out[20])
{
	uint32_t h[] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
	uint64_t bits = len * 8;
	uint8_t tail[128] = {0};
	size_t padded;

	while (len >= 64) {
		transform(h, message);
		message += 64; len -= 64;
	}
	memcpy(tail, message, len);
	tail[len] = 128;
	padded = len < 56 ? 64 : 128;
	for (unsigned i = 0; i < 8; i++)
		tail[padded-1-i] = (uint8_t)(bits >> (8*i));
	transform(h, tail);
	if (padded == 128)
		transform(h, tail + 64);
	for (unsigned i = 0; i < 20; i++)
		out[i] = (uint8_t)(h[i/4] >> (24-8*(i%4)));
}

/* WPA bounds: key <= 63 and payload <= 36. */
static void mac(const char *key, size_t k, const uint8_t *message, size_t len, uint8_t out[20])
{
	uint8_t inner[100], outer[84];

	memset(inner, 0x36, 64);
	memset(outer, 0x5c, 64);
	for (unsigned i = 0; i < k; i++) {
		inner[i] ^= (uint8_t)key[i];
		outer[i] ^= (uint8_t)key[i];
	}
	memcpy(inner + 64, message, len);
	sha1(inner, 64 + len, outer + 64);
	sha1(outer, sizeof(outer), out);
}

static void psk_bytes(const char *psk, const char *ssid, uint8_t result[32])
{
	uint8_t salt[36] = {0}, u[20], x[20];
	size_t sl = strlen(ssid), pl = strlen(psk);

	memcpy(salt, ssid, sl);
	for (unsigned i = 0; i < 2; i++) {
		salt[sl+3] = i + 1;
		mac(psk, pl, salt, sl+4, u);
		memcpy(x, u, 20);
		for (unsigned round = 1; round < 4096; round++) {
			mac(psk, pl, u, sizeof(u), u);
			for (unsigned j = 0; j < 20; j++)
				x[j] ^= u[j];
		}
		memcpy(result + 20*i, x, i ? 12 : 20);
	}
}

static void hex(const uint8_t *input, size_t len, char *out)
{
	static const char digits[] = "0123456789abcdef";

	for (size_t i = 0; i < len; i++) {
		out[2*i] = digits[input[i] >> 4];
		out[2*i+1] = digits[input[i] & 15];
	}
	out[2*len] = '\0';
}

int config_wifi(int argc, char **argv)
{
	const char *ssid = argv[0], *pass = argc > 1 ? argv[1] : "";
	size_t n = strlen(ssid), len = strlen(pass);
	char network[65], key[65], *wpa, *iface;
	uint8_t derived[32];
	int ret = 1;

	if (!n || n > 32)
		return config_error("SSID must be 1-32 bytes.");
	if (len && (len < 8 || len > 63))
		return config_error("Passphrase must be 8 to 63 characters.");
	if (!config_persist(config_root()))
		return config_error("/persist is not mounted.");
	hex((const uint8_t *)ssid, n, network);
	if (len) {
		psk_bytes(pass, ssid, derived);
		hex(derived, sizeof(derived), key);
	}
	wpa = config_path(config_root(), "/persist/etc/wpa_supplicant.conf");
	iface = config_path(config_root(), "/etc/network/interfaces.d/wlan0");
	if (wpa && iface && !config_save(wpa, 0600,
	    "ctrl_interface=/run/wpa_supplicant\nupdate_config=1\n\nnetwork={\n    ssid=%s\n    %s%s\n}\n",
	    network, len ? "psk=" : "key_mgmt=NONE", len ? key : "") &&
	    (!access(iface, F_OK) || !config_save(iface, 0644,
	    "auto wlan0\niface wlan0 inet dhcp\n  hostname $(hostname)\n  wpa-conf /persist/etc/wpa_supplicant.conf\n")))
		ret = *config_root() || access("/etc/init.d/S40network", X_OK) ? 0 :
			config_service("/etc/init.d/S40network", "restart");
	free(wpa); free(iface);
	return ret;
}

#define MAX_WIFI_NETS 64

struct wifi_net {
	char ssid[33];
	int signal;
	bool has_signal;
	char security[16];
};

static FILE *spawn_read(char *const args[], pid_t *out_pid)
{
	int p[2], rc, count = 0;
	char **dup_args;
	posix_spawn_file_actions_t fa;
	pid_t pid;

	*out_pid = -1;
	while (args[count])
		count++;
	dup_args = calloc((size_t)count + 1, sizeof(*dup_args));
	if (!dup_args)
		return NULL;
	for (int i = 0; i < count; i++) {
		dup_args[i] = strdup(args[i]);
		if (!dup_args[i]) {
			while (--i >= 0)
				free(dup_args[i]);
			free(dup_args);
			return NULL;
		}
	}
	if (pipe(p) < 0) {
		for (int i = 0; i < count; i++)
			free(dup_args[i]);
		free(dup_args);
		return NULL;
	}
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addclose(&fa, p[0]);
	posix_spawn_file_actions_adddup2(&fa, p[1], STDOUT_FILENO);
	posix_spawn_file_actions_addclose(&fa, p[1]);
	posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
	rc = posix_spawnp(&pid, dup_args[0], &fa, NULL, dup_args, environ);
	posix_spawn_file_actions_destroy(&fa);
	for (int i = 0; i < count; i++)
		free(dup_args[i]);
	free(dup_args);
	close(p[1]);
	if (rc) {
		close(p[0]);
		return NULL;
	}
	FILE *fp = fdopen(p[0], "r");
	if (!fp) {
		close(p[0]);
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
		return NULL;
	}
	*out_pid = pid;
	return fp;
}

static int spawn_close(FILE *fp, pid_t pid)
{
	int status = 0, rc;

	if (fp)
		fclose(fp);
	if (pid <= 0)
		return 1;
	do {
		rc = waitpid(pid, &status, 0);
	} while (rc < 0 && errno == EINTR);
	return rc < 0 || !WIFEXITED(status) ? 1 : WEXITSTATUS(status);
}

static bool valid_scan_ssid(const char *s)
{
	size_t len;

	if (!s || !*s)
		return false;
	/* Skip hidden/null-escaped SSIDs such as \x00\x00... */
	if (!strncmp(s, "\\x00", 4))
		return false;
	if (strpbrk(s, "\r\n\t\033"))
		return false;
	len = strlen(s);
	return len > 0 && len <= 32;
}

static void add_wifi_net(struct wifi_net *nets, size_t *count,
			 const char *ssid, int signal, bool has_signal,
			 const char *security)
{
	if (!valid_scan_ssid(ssid))
		return;
	for (size_t i = 0; i < *count; i++) {
		if (!strcmp(nets[i].ssid, ssid)) {
			if (has_signal && (!nets[i].has_signal || signal > nets[i].signal)) {
				nets[i].signal = signal;
				nets[i].has_signal = true;
			}
			if (!strcmp(nets[i].security, "Open") && strcmp(security, "Open")) {
				snprintf(nets[i].security, sizeof(nets[i].security), "%s", security);
			}
			return;
		}
	}
	if (*count >= MAX_WIFI_NETS)
		return;
	struct wifi_net *n = &nets[(*count)++];
	snprintf(n->ssid, sizeof(n->ssid), "%s", ssid);
	n->signal = signal;
	n->has_signal = has_signal;
	snprintf(n->security, sizeof(n->security), "%s", security);
}

static bool scan_iw(struct wifi_net *nets, size_t *count)
{
	char *args[] = {"iw", "dev", "wlan0", "scan", NULL};
	pid_t pid = -1;
	FILE *fp = spawn_read(args, &pid);
	char line[512];
	char cur_ssid[64] = "";
	char cur_sec[16] = "Open";
	int cur_sig = -999;
	bool cur_has_sig = false;

	if (!fp)
		return false;
	while (fgets(line, sizeof(line), fp)) {
		line[strcspn(line, "\r\n")] = '\0';
		if (!strncmp(line, "BSS ", 4)) {
			if (cur_ssid[0])
				add_wifi_net(nets, count, cur_ssid, cur_sig, cur_has_sig, cur_sec);
			cur_ssid[0] = '\0';
			strcpy(cur_sec, "Open");
			cur_sig = -999;
			cur_has_sig = false;
			continue;
		}
		char *p = line + strspn(line, " \t");
		if (!strncmp(p, "SSID: ", 6)) {
			snprintf(cur_ssid, sizeof(cur_ssid), "%s", p + 6);
		} else if (!strncmp(p, "signal: ", 8)) {
			cur_sig = (int)strtol(p + 8, NULL, 10);
			cur_has_sig = true;
		} else if (!strncmp(p, "RSN:", 4)) {
			strcpy(cur_sec, "WPA2/3");
		} else if (!strncmp(p, "WPA:", 4) && !strcmp(cur_sec, "Open")) {
			strcpy(cur_sec, "WPA");
		} else if (!strncmp(p, "capability:", 11) && strstr(p, "Privacy") &&
			   !strcmp(cur_sec, "Open")) {
			strcpy(cur_sec, "Secured");
		}
	}
	if (cur_ssid[0])
		add_wifi_net(nets, count, cur_ssid, cur_sig, cur_has_sig, cur_sec);
	return spawn_close(fp, pid) == 0;
}

static bool scan_wpa_cli(struct wifi_net *nets, size_t *count)
{
	char *trig[] = {"wpa_cli", "-i", "wlan0", "scan", NULL};
	char *res[] = {"wpa_cli", "-i", "wlan0", "scan_results", NULL};
	pid_t pid = -1;
	FILE *fp;
	char line[512];

	fp = spawn_read(trig, &pid);
	if (fp) {
		bool ok = false;
		while (fgets(line, sizeof(line), fp))
			if (!strncmp(line, "OK", 2))
				ok = true;
		spawn_close(fp, pid);
		if (ok)
			sleep(2);
	}
	fp = spawn_read(res, &pid);
	if (!fp)
		return false;
	while (fgets(line, sizeof(line), fp)) {
		line[strcspn(line, "\r\n")] = '\0';
		if (!strncmp(line, "bssid", 5))
			continue;
		char *p = line;
		char *bssid = strsep(&p, "\t");
		char *freq = strsep(&p, "\t");
		char *sig = strsep(&p, "\t");
		char *flags = strsep(&p, "\t");
		char *ssid = p;
		const char *sec = "Open";

		if (!bssid || !freq || !sig || !flags || !ssid)
			continue;
		if (strstr(flags, "WPA3") || strstr(flags, "SAE"))
			sec = "WPA3";
		else if (strstr(flags, "WPA2"))
			sec = "WPA2";
		else if (strstr(flags, "WPA"))
			sec = "WPA";
		else if (strstr(flags, "WEP"))
			sec = "WEP";
		add_wifi_net(nets, count, ssid, (int)strtol(sig, NULL, 10), true, sec);
	}
	return spawn_close(fp, pid) == 0;
}

static int cmp_wifi_net(const void *a, const void *b)
{
	const struct wifi_net *na = a, *nb = b;

	if (na->has_signal != nb->has_signal)
		return nb->has_signal - na->has_signal;
	if (na->signal != nb->signal)
		return nb->signal - na->signal;
	return strcmp(na->ssid, nb->ssid);
}

int config_wifi_scan(void)
{
	struct wifi_net nets[MAX_WIFI_NETS];
	size_t count = 0;
	bool ok;

	if (*config_root())
		return config_error("Wi-Fi scan requires the live system.");
	if (access("/sys/class/net/wlan0", F_OK) != 0)
		return config_error("wlan0 interface is not available.");
	ok = scan_iw(nets, &count);
	if (!ok || count == 0)
		ok |= scan_wpa_cli(nets, &count);
	if (!ok && count == 0)
		return config_error("Wi-Fi scan failed.");
	if (count > 1)
		qsort(nets, count, sizeof(nets[0]), cmp_wifi_net);
	for (size_t i = 0; i < count; i++) {
		if (nets[i].has_signal)
			printf("%s\t%d dBm\t%s\n", nets[i].ssid, nets[i].signal, nets[i].security);
		else
			printf("%s\t-\t%s\n", nets[i].ssid, nets[i].security);
	}
	return 0;
}
