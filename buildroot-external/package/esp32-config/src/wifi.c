// SPDX-License-Identifier: GPL-2.0-only
/* IEEE 802.11i WPA passphrase derivation (PBKDF2-HMAC-SHA1, 4096 rounds). */
#include "settings.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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
		return config_error("SSID must be 1–32 bytes.");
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
