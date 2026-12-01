// SPDX-License-Identifier: GPL-2.0-only
/*
 * Manage and persist Espressif DT overlays (ESP32-P4 / generic /dev/esp32-overlay).
 * Patches parameters via libfdt, applies/removes live overlays TRANSACTIONALLY
 * through the kernel misc device, and maintains /persist/etc/esp32-conf/overlays.conf
 * for boot-time replay.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libfdt.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp32s31-overlay.h"

#define DEFAULT_OVERLAY_DIR "/usr/lib/esp32-overlays"
#define DEFAULT_OVERLAY_PREFIX "esp32p4-overlay-"
#define OVERLAY_SUFFIX ".dtbo"
#define OVERLAY_DEVICE "/dev/esp32-overlay"
#define FALLBACK_DEVICE "/dev/s31-overlay"
#define DEFAULT_PERSIST_FILE "/persist/etc/esp32-conf/overlays.conf"
#define DEFAULT_CURRENT_FILE "/run/esp32-overlay.current"
#define DEFAULT_LOCK_FILE "/run/esp32-overlay.lock"

#define MAX_LINE_LEN 512
#define MAX_ARGS 32
#define MAX_PARAMS 32
#define MAX_CHOICES 32

struct param_spec {
	int node;
	char name[64];
	uint32_t def_val;
	uint32_t choices[MAX_CHOICES];
	size_t nchoices;
};

struct manifest_entry {
	char name[S31_OVERLAY_NAME_LEN];
	char line[MAX_LINE_LEN]; /* "<name>[ key=val ...]" */
};

struct kv_pair {
	char key[64];
	char val[64];
};

static const char *cfg_overlay_dir(void)
{
	const char *p = getenv("ESP32_OVERLAY_DIR");
	return (p && *p) ? p : DEFAULT_OVERLAY_DIR;
}

static const char *cfg_overlay_prefix(void)
{
	const char *p = getenv("ESP32_OVERLAY_PREFIX");
	return (p && *p) ? p : DEFAULT_OVERLAY_PREFIX;
}

static const char *cfg_persist_file(void)
{
	const char *p = getenv("ESP32_OVERLAY_PERSIST");
	return (p && *p) ? p : DEFAULT_PERSIST_FILE;
}

static const char *cfg_current_file(void)
{
	const char *p = getenv("ESP32_OVERLAY_CURRENT");
	return (p && *p) ? p : DEFAULT_CURRENT_FILE;
}

static const char *cfg_lock_file(void)
{
	const char *p = getenv("ESP32_OVERLAY_LOCK");
	return (p && *p) ? p : DEFAULT_LOCK_FILE;
}

static int valid_name(const char *name)
{
	size_t i, len = strlen(name);

	if (!len || len >= S31_OVERLAY_NAME_LEN)
		return 0;
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)name[i];
		if (!(islower(c) || isdigit(c) || c == '-' || c == '_'))
			return 0;
	}
	return 1;
}

static int ensure_parent_dir(const char *path, mode_t mode)
{
	char buf[PATH_MAX];
	char *slash;

	if (snprintf(buf, sizeof(buf), "%s", path) >= (int)sizeof(buf)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	for (slash = buf + 1; *slash; slash++) {
		if (*slash != '/')
			continue;
		*slash = '\0';
		if (mkdir(buf, mode) < 0 && errno != EEXIST)
			return -1;
		*slash = '/';
	}
	return 0;
}

static int acquire_lock(void)
{
	const char *lpath = cfg_lock_file();
	int fd;

	if (ensure_parent_dir(lpath, 0755) < 0)
		return -1;
	fd = open(lpath, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	if (flock(fd, LOCK_EX) < 0) {
		int saved = errno;
		close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

static int open_overlay_dev(int flags)
{
	const char *env = getenv("ESP32_OVERLAY_DEV");
	int fd;

	if (env && *env)
		return open(env, flags | O_CLOEXEC);
	fd = open(OVERLAY_DEVICE, flags | O_CLOEXEC);
	if (fd < 0 && errno == ENOENT)
		fd = open(FALLBACK_DEVICE, flags | O_CLOEXEC);
	return fd;
}

static int build_dtbo_path(const char *name, char *out, size_t cap)
{
	int n;

	if (!valid_name(name)) {
		errno = EINVAL;
		return -1;
	}
	n = snprintf(out, cap, "%s/%s%s%s",
		     cfg_overlay_dir(), cfg_overlay_prefix(), name, OVERLAY_SUFFIX);
	if (n < 0 || (size_t)n >= cap) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return 0;
}

static int load_dtbo(const char *path, void **out_buf, size_t max_size)
{
	FILE *f;
	void *buf;
	size_t nread;
	int ret;

	f = fopen(path, "rb");
	if (!f)
		return -1;
	buf = malloc(max_size);
	if (!buf) {
		fclose(f);
		errno = ENOMEM;
		return -1;
	}
	nread = fread(buf, 1, max_size, f);
	if (ferror(f)) {
		int saved = errno;
		fclose(f);
		free(buf);
		errno = saved;
		return -1;
	}
	if (fgetc(f) != EOF || ferror(f)) {
		fclose(f);
		free(buf);
		errno = E2BIG;
		return -1;
	}
	fclose(f);

	if (nread < sizeof(struct fdt_header) || fdt_check_header(buf) != 0 ||
	    fdt_totalsize(buf) > nread) {
		free(buf);
		errno = EINVAL;
		return -1;
	}
	ret = fdt_open_into(buf, buf, (int)max_size);
	if (ret) {
		free(buf);
		errno = EINVAL;
		return -1;
	}
	*out_buf = buf;
	return 0;
}

static int parse_u32_exact(const char *s, uint32_t *out)
{
	char *end = NULL;
	unsigned long long v;

	if (!s || !*s || isspace((unsigned char)*s) || *s == '-')
		return -1;
	errno = 0;
	v = strtoull(s, &end, 0);
	if (errno || end == s || *end || v > UINT32_MAX)
		return -1;
	*out = (uint32_t)v;
	return 0;
}

static int collect_params(const void *fdt, struct param_spec *specs, size_t *count)
{
	int node = -1;
	size_t n = 0;

	while ((node = fdt_next_node(fdt, node, NULL)) >= 0) {
		const char *pname;
		const fdt32_t *pvals, *cur;
		int plen = 0, vlen = 0, clen = 0;

		pname = fdt_getprop(fdt, node, "espressif,param-name", &plen);
		if (!pname)
			continue;
		if (plen <= 0 || strnlen(pname, (size_t)plen) == (size_t)plen ||
		    strlen(pname) >= sizeof(specs[n].name))
			return -1;
		pvals = fdt_getprop(fdt, node, "espressif,param-values", &vlen);
		if (!pvals || vlen <= 0 || vlen % (int)sizeof(fdt32_t) != 0)
			return -1;
		if (n >= MAX_PARAMS)
			return -1;

		memset(&specs[n], 0, sizeof(specs[n]));
		specs[n].node = node;
		snprintf(specs[n].name, sizeof(specs[n].name), "%s", pname);

		specs[n].nchoices = (size_t)vlen / sizeof(fdt32_t);
		if (specs[n].nchoices > MAX_CHOICES)
			return -1;
		for (size_t i = 0; i < specs[n].nchoices; i++)
			specs[n].choices[i] = fdt32_to_cpu(pvals[i]);

		cur = fdt_getprop(fdt, node, pname, &clen);
		if (cur && clen == (int)sizeof(fdt32_t))
			specs[n].def_val = fdt32_to_cpu(*cur);
		else
			specs[n].def_val = specs[n].choices[0];
		n++;
	}
	*count = n;
	return 0;
}

static int parse_manifest_line(const char *raw, struct manifest_entry *ent)
{
	char copy[MAX_LINE_LEN];
	const char *payload;
	char *eq, *sp;

	if (snprintf(copy, sizeof(copy), "%s", raw) >= (int)sizeof(copy))
		return -1;

	/* Strip trailing CR/LF/whitespace. */
	size_t len = strlen(copy);
	while (len > 0 && (copy[len - 1] == '\n' || copy[len - 1] == '\r' ||
			   copy[len - 1] == ' ' || copy[len - 1] == '\t'))
		copy[--len] = '\0';

	if (!copy[0] || copy[0] == '#')
		return 0;

	if (strncmp(copy, "overlay.", 8) == 0 && (eq = strchr(copy, '=')) != NULL) {
		*eq = '\0';
		const char *key_name = copy + 8;
		payload = eq + 1;
		while (*payload == ' ' || *payload == '\t')
			payload++;
		if (!valid_name(key_name) || !*payload)
			return -1;
		sp = strpbrk(payload, " \t");
		size_t tok_len = sp ? (size_t)(sp - payload) : strlen(payload);
		if (tok_len != strlen(key_name) || strncmp(key_name, payload, tok_len) != 0)
			return -1;
	} else {
		payload = copy;
		while (*payload == ' ' || *payload == '\t')
			payload++;
		sp = strpbrk(payload, " \t");
		size_t tok_len = sp ? (size_t)(sp - payload) : strlen(payload);
		if (!tok_len || tok_len >= S31_OVERLAY_NAME_LEN)
			return -1;
		char tmp_name[S31_OVERLAY_NAME_LEN];
		memcpy(tmp_name, payload, tok_len);
		tmp_name[tok_len] = '\0';
		if (!valid_name(tmp_name))
			return -1;
	}

	sp = strpbrk(payload, " \t");
	size_t name_len = sp ? (size_t)(sp - payload) : strlen(payload);
	if (!name_len || name_len >= sizeof(ent->name))
		return -1;
	memcpy(ent->name, payload, name_len);
	ent->name[name_len] = '\0';
	if (!valid_name(ent->name))
		return -1;
	if (snprintf(ent->line, sizeof(ent->line), "%s", payload) >= (int)sizeof(ent->line))
		return -1;
	return 1;
}

static int read_manifest(const char *path, struct manifest_entry *entries, size_t *count)
{
	FILE *f;
	char line[MAX_LINE_LEN];
	size_t n = 0;

	*count = 0;
	f = fopen(path, "r");
	if (!f)
		return (errno == ENOENT) ? 0 : -1;

	while (fgets(line, sizeof(line), f)) {
		struct manifest_entry ent;
		int rc = parse_manifest_line(line, &ent);
		if (rc < 0) {
			fclose(f);
			errno = EINVAL;
			return -1;
		}
		if (rc == 0)
			continue;
		if (n >= S31_OVERLAY_MAX_ACTIVE) {
			fclose(f);
			errno = E2BIG;
			return -1;
		}
		/* Deduplicate by overlay name, keeping latest. */
		bool replaced = false;
		for (size_t i = 0; i < n; i++) {
			if (strcmp(entries[i].name, ent.name) == 0) {
				entries[i] = ent;
				replaced = true;
				break;
			}
		}
		if (!replaced)
			entries[n++] = ent;
	}
	if (ferror(f)) {
		int saved = errno;
		fclose(f);
		errno = saved;
		return -1;
	}
	fclose(f);
	*count = n;
	return 0;
}

static int write_manifest(const char *path, const struct manifest_entry *entries,
			  size_t count, mode_t mode)
{
	char tmp[PATH_MAX];
	int fd;
	FILE *f;

	if (ensure_parent_dir(path, 0700) < 0)
		return -1;
	if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	if (fd < 0)
		return -1;
	f = fdopen(fd, "w");
	if (!f) {
		int saved = errno;
		close(fd);
		unlink(tmp);
		errno = saved;
		return -1;
	}
	for (size_t i = 0; i < count; i++) {
		if (fprintf(f, "overlay.%s=%s\n", entries[i].name, entries[i].line) < 0) {
			int saved = errno;
			fclose(f);
			unlink(tmp);
			errno = saved;
			return -1;
		}
	}
	if (fflush(f) != 0 || fsync(fileno(f)) != 0 || fchmod(fileno(f), mode) != 0) {
		int saved = errno;
		fclose(f);
		unlink(tmp);
		errno = saved;
		return -1;
	}
	if (fclose(f) != 0 || rename(tmp, path) != 0) {
		int saved = errno;
		unlink(tmp);
		errno = saved;
		return -1;
	}
	return 0;
}

static int manifest_upsert(const char *path, const struct manifest_entry *ent, mode_t mode)
{
	struct manifest_entry entries[S31_OVERLAY_MAX_ACTIVE];
	size_t count = 0;
	bool found = false;

	if (read_manifest(path, entries, &count) < 0)
		return -1;
	for (size_t i = 0; i < count; i++) {
		if (strcmp(entries[i].name, ent->name) == 0) {
			entries[i] = *ent;
			found = true;
			break;
		}
	}
	if (!found) {
		if (count >= S31_OVERLAY_MAX_ACTIVE) {
			errno = E2BIG;
			return -1;
		}
		entries[count++] = *ent;
	}
	return write_manifest(path, entries, count, mode);
}

static int manifest_remove(const char *path, const char *name, mode_t mode, bool *removed)
{
	struct manifest_entry entries[S31_OVERLAY_MAX_ACTIVE];
	struct manifest_entry kept[S31_OVERLAY_MAX_ACTIVE];
	size_t count = 0, out = 0;

	if (removed)
		*removed = false;
	if (read_manifest(path, entries, &count) < 0)
		return -1;
	for (size_t i = 0; i < count; i++) {
		if (strcmp(entries[i].name, name) == 0) {
			if (removed)
				*removed = true;
			continue;
		}
		kept[out++] = entries[i];
	}
	if (removed && !*removed)
		return 0;
	return write_manifest(path, kept, out, mode);
}

static const char *lookup_entry_param(const struct manifest_entry *ent, const char *key,
				      char *buf, size_t cap)
{
	char line[MAX_LINE_LEN];
	char *save = NULL, *tok;
	size_t klen = strlen(key);

	if (!ent || !ent->line[0])
		return NULL;
	snprintf(line, sizeof(line), "%s", ent->line);
	/* Skip overlay name token. */
	tok = strtok_r(line, " \t", &save);
	(void)tok;
	while ((tok = strtok_r(NULL, " \t", &save)) != NULL) {
		if (strncmp(tok, key, klen) == 0 && tok[klen] == '=') {
			snprintf(buf, cap, "%s", tok + klen + 1);
			return buf;
		}
	}
	return NULL;
}

static int cmp_str(const void *a, const void *b)
{
	const char *sa = *(const char *const *)a;
	const char *sb = *(const char *const *)b;
	return strcmp(sa, sb);
}

static int cmd_list(void)
{
	const char *dir_path = cfg_overlay_dir();
	const char *prefix = cfg_overlay_prefix();
	size_t plen = strlen(prefix), slen = strlen(OVERLAY_SUFFIX);
	DIR *dir;
	struct dirent *de;
	char *names[128];
	size_t count = 0;

	dir = opendir(dir_path);
	if (!dir) {
		perror(dir_path);
		return 1;
	}
	while ((de = readdir(dir)) != NULL) {
		size_t dlen = strlen(de->d_name);
		if (dlen <= plen + slen)
			continue;
		if (strncmp(de->d_name, prefix, plen) != 0)
			continue;
		if (strcmp(de->d_name + dlen - slen, OVERLAY_SUFFIX) != 0)
			continue;
		size_t nlen = dlen - plen - slen;
		if (nlen >= S31_OVERLAY_NAME_LEN)
			continue;
		char candidate[S31_OVERLAY_NAME_LEN];
		memcpy(candidate, de->d_name + plen, nlen);
		candidate[nlen] = '\0';
		if (!valid_name(candidate))
			continue;
		if (count < 128)
			names[count++] = strdup(candidate);
	}
	closedir(dir);

	qsort(names, count, sizeof(names[0]), cmp_str);
	for (size_t i = 0; i < count; i++) {
		puts(names[i]);
		free(names[i]);
	}
	return 0;
}

static int query_active_list(struct s31_overlay_list *list)
{
	int fd, ret;

	memset(list, 0, sizeof(*list));
	fd = open_overlay_dev(O_RDONLY);
	if (fd < 0)
		return -1;
	ret = ioctl(fd, S31_OVERLAY_IOC_LIST, list);
	close(fd);
	return ret;
}

static int cmd_status(void)
{
	struct s31_overlay_list list;
	struct manifest_entry entries[S31_OVERLAY_MAX_ACTIVE];
	size_t pcount = 0;

	if (query_active_list(&list) < 0) {
		perror("esp32-overlay status");
		return 1;
	}
	for (uint32_t i = 0; i < list.count && i < S31_OVERLAY_MAX_ACTIVE; i++)
		printf("active: %s (id=%d)\n", list.items[i].name, list.items[i].id);

	if (read_manifest(cfg_persist_file(), entries, &pcount) == 0) {
		for (size_t i = 0; i < pcount; i++)
			printf("persisted: %s\n", entries[i].line);
	}
	return 0;
}

static int cmd_inspect(const char *name)
{
	char path[PATH_MAX];
	void *fdt = NULL;
	struct s31_overlay_list list;
	struct manifest_entry persisted[S31_OVERLAY_MAX_ACTIVE], current[S31_OVERLAY_MAX_ACTIVE];
	struct manifest_entry *saved_ent = NULL, *cur_ent = NULL;
	struct param_spec specs[MAX_PARAMS];
	size_t pcount = 0, ccount = 0, nspecs = 0;
	bool active = false;
	const fdt32_t *gclaims;
	const char *rclaims;
	int len = 0;

	if (build_dtbo_path(name, path, sizeof(path)) < 0 ||
	    load_dtbo(path, &fdt, S31_OVERLAY_MAX_SIZE) < 0) {
		perror(name);
		return 1;
	}
	if (collect_params(fdt, specs, &nspecs) < 0) {
		free(fdt);
		fprintf(stderr, "%s: malformed parameter metadata\n", name);
		return 1;
	}

	if (query_active_list(&list) == 0) {
		for (uint32_t i = 0; i < list.count && i < S31_OVERLAY_MAX_ACTIVE; i++) {
			if (strcmp(list.items[i].name, name) == 0) {
				active = true;
				break;
			}
		}
	}
	if (read_manifest(cfg_persist_file(), persisted, &pcount) == 0) {
		for (size_t i = 0; i < pcount; i++) {
			if (strcmp(persisted[i].name, name) == 0) {
				saved_ent = &persisted[i];
				break;
			}
		}
	}
	if (read_manifest(cfg_current_file(), current, &ccount) == 0) {
		for (size_t i = 0; i < ccount; i++) {
			if (strcmp(current[i].name, name) == 0) {
				cur_ent = &current[i];
				break;
			}
		}
	}

	printf("name\t%s\n", name);
	printf("active\t%d\n", active ? 1 : 0);
	printf("persisted\t%d\n", saved_ent ? 1 : 0);

	printf("gpio_claims\t");
	gclaims = fdt_getprop(fdt, 0, "espressif,gpio-claims", &len);
	if (gclaims && len > 0 && len % (int)sizeof(fdt32_t) == 0) {
		size_t ng = (size_t)len / sizeof(fdt32_t);
		for (size_t i = 0; i < ng; i++)
			printf("%s%u", i ? "," : "", fdt32_to_cpu(gclaims[i]));
		putchar('\n');
	} else {
		puts("-");
	}

	printf("resources\t");
	rclaims = fdt_getprop(fdt, 0, "espressif,resource-claims", &len);
	if (rclaims && len > 0) {
		const char *p = rclaims;
		bool first = true;
		while (p < rclaims + len && *p) {
			printf("%s%s", first ? "" : ",", p);
			first = false;
			p += strlen(p) + 1;
		}
		if (first)
			putchar('-');
		putchar('\n');
	} else {
		puts("-");
	}

	for (size_t i = 0; i < nspecs; i++) {
		char cbuf[64], sbuf[64];
		const char *cur_s = NULL, *sav_s = NULL;

		if (active)
			cur_s = lookup_entry_param(cur_ent, specs[i].name, cbuf, sizeof(cbuf));
		if (saved_ent)
			sav_s = lookup_entry_param(saved_ent, specs[i].name, sbuf, sizeof(sbuf));

		printf("parameter\t%s\t%u\t%s\t%s\t",
		       specs[i].name, specs[i].def_val,
		       (active && !cur_s) ? "-" : (cur_s ? cur_s : "-"),
		       sav_s ? sav_s : "-");
		for (size_t j = 0; j < specs[i].nchoices; j++)
			printf("%s%u", j ? "," : "", specs[i].choices[j]);
		putchar('\n');
	}

	free(fdt);
	return 0;
}

static int apply_internal(const char *name, int npairs, struct kv_pair *pairs, bool is_volatile)
{
	char path[PATH_MAX];
	void *fdt = NULL;
	struct param_spec specs[MAX_PARAMS];
	size_t nspecs = 0;
	struct manifest_entry ent;
	int fd, ret, fdt_size;
	ssize_t wr;

	if (build_dtbo_path(name, path, sizeof(path)) < 0) {
		fprintf(stderr, "Invalid overlay name '%s'\n", name);
		return 1;
	}
	if (load_dtbo(path, &fdt, S31_OVERLAY_MAX_SIZE) < 0) {
		perror(path);
		return 1;
	}
	if (collect_params(fdt, specs, &nspecs) < 0) {
		free(fdt);
		fprintf(stderr, "%s: malformed parameter metadata\n", name);
		return 1;
	}

	memset(&ent, 0, sizeof(ent));
	snprintf(ent.name, sizeof(ent.name), "%s", name);
	snprintf(ent.line, sizeof(ent.line), "%s", name);

	for (int i = 0; i < npairs; i++) {
		struct param_spec *match = NULL;
		uint32_t uval = 0;
		bool allowed = false;
		char piece[140];

		for (size_t j = 0; j < nspecs; j++) {
			if (strcmp(specs[j].name, pairs[i].key) == 0) {
				match = &specs[j];
				break;
			}
		}
		if (!match) {
			free(fdt);
			fprintf(stderr, "%s: unknown parameter '%s'\n", name, pairs[i].key);
			return 1;
		}
		if (parse_u32_exact(pairs[i].val, &uval) < 0) {
			free(fdt);
			fprintf(stderr, "%s: invalid integer value '%s' for '%s'\n",
				name, pairs[i].val, pairs[i].key);
			return 1;
		}
		for (size_t j = 0; j < match->nchoices; j++) {
			if (match->choices[j] == uval) {
				allowed = true;
				break;
			}
		}
		if (!allowed) {
			free(fdt);
			fprintf(stderr, "%s: value %u is not allowed for '%s'\n",
				name, uval, pairs[i].key);
			return 1;
		}
		ret = fdt_setprop_u32(fdt, match->node, match->name, uval);
		if (ret) {
			free(fdt);
			fprintf(stderr, "%s: fdt_setprop_u32(%s): %s\n",
				name, match->name, fdt_strerror(ret));
			return 1;
		}
		snprintf(piece, sizeof(piece), " %s=%u", match->name, uval);
		if (strlen(ent.line) + strlen(piece) >= sizeof(ent.line)) {
			free(fdt);
			fprintf(stderr, "%s: configuration line too long\n", name);
			return 1;
		}
		strcat(ent.line, piece);
	}

	ret = fdt_pack(fdt);
	if (ret) {
		free(fdt);
		fprintf(stderr, "%s: fdt_pack: %s\n", name, fdt_strerror(ret));
		return 1;
	}
	fdt_size = fdt_totalsize(fdt);

	fd = open_overlay_dev(O_RDWR);
	if (fd < 0) {
		perror("open overlay device");
		free(fdt);
		return 1;
	}
	wr = write(fd, fdt, (size_t)fdt_size);
	if (wr != fdt_size) {
		int saved = errno ? errno : EIO;
		close(fd);
		free(fdt);
		errno = saved;
		perror(name);
		return 1;
	}
	close(fd);
	free(fdt);

	if (manifest_upsert(cfg_current_file(), &ent, 0644) < 0) {
		perror(cfg_current_file());
		return 1;
	}
	if (!is_volatile && manifest_upsert(cfg_persist_file(), &ent, 0644) < 0) {
		perror(cfg_persist_file());
		return 1;
	}
	return 0;
}

static int parse_kv_args(int argc, char **argv, int start, int *npairs,
			 struct kv_pair *pairs, bool *is_volatile)
{
	*npairs = 0;
	*is_volatile = false;

	for (int i = start; i < argc; i++) {
		if (strcmp(argv[i], "--volatile") == 0) {
			*is_volatile = true;
			continue;
		}
		const char *eq = strchr(argv[i], '=');
		if (!eq || eq == argv[i] || !eq[1]) {
			fprintf(stderr, "Invalid argument '%s' (expected key=value or --volatile)\n",
				argv[i]);
			return -1;
		}
		if (*npairs >= MAX_ARGS) {
			fprintf(stderr, "Too many parameter overrides\n");
			return -1;
		}
		size_t klen = (size_t)(eq - argv[i]);
		if (klen >= sizeof(pairs[*npairs].key) ||
		    strlen(eq + 1) >= sizeof(pairs[*npairs].val)) {
			fprintf(stderr, "Parameter override too long: '%s'\n", argv[i]);
			return -1;
		}
		memcpy(pairs[*npairs].key, argv[i], klen);
		pairs[*npairs].key[klen] = '\0';
		snprintf(pairs[*npairs].val, sizeof(pairs[*npairs].val), "%s", eq + 1);
		(*npairs)++;
	}
	return 0;
}

static int cmd_apply(int argc, char **argv)
{
	const char *name = argv[2];
	struct kv_pair pairs[MAX_ARGS];
	int npairs = 0, lock_fd, rc;
	bool is_volatile = false;

	if (parse_kv_args(argc, argv, 3, &npairs, pairs, &is_volatile) < 0)
		return 2;
	lock_fd = acquire_lock();
	if (lock_fd < 0) {
		perror(cfg_lock_file());
		return 1;
	}
	rc = apply_internal(name, npairs, pairs, is_volatile);
	close(lock_fd);
	return rc;
}

static int cmd_remove(int argc, char **argv)
{
	const char *name = argv[2];
	bool is_volatile = false;
	struct s31_overlay_name req = {0};
	int lock_fd, fd, ret;
	bool removed_cur = false, removed_pers = false;

	for (int i = 3; i < argc; i++) {
		if (strcmp(argv[i], "--volatile") == 0)
			is_volatile = true;
		else
			return 2;
	}
	if (!valid_name(name)) {
		fprintf(stderr, "Invalid overlay name '%s'\n", name);
		return 1;
	}
	lock_fd = acquire_lock();
	if (lock_fd < 0) {
		perror(cfg_lock_file());
		return 1;
	}

	fd = open_overlay_dev(O_RDWR);
	if (fd < 0) {
		perror("open overlay device");
		close(lock_fd);
		return 1;
	}
	snprintf(req.name, sizeof(req.name), "%s", name);
	ret = ioctl(fd, S31_OVERLAY_IOC_REMOVE_NAME, &req);
	int saved = errno;
	close(fd);

	if (manifest_remove(cfg_current_file(), name, 0644, &removed_cur) < 0) {
		perror(cfg_current_file());
		close(lock_fd);
		return 1;
	}
	if (!is_volatile && manifest_remove(cfg_persist_file(), name, 0644, &removed_pers) < 0) {
		perror(cfg_persist_file());
		close(lock_fd);
		return 1;
	}

	if (ret < 0) {
		if (saved == ENOENT && (removed_pers || removed_cur)) {
			close(lock_fd);
			return 0;
		}
		errno = saved;
		perror(name);
		close(lock_fd);
		return 1;
	}

	close(lock_fd);
	return 0;
}

static int cmd_remove_all(int argc, char **argv)
{
	bool is_volatile = false;
	struct manifest_entry empty[1];
	int lock_fd, fd, ret;

	for (int i = 2; i < argc; i++) {
		if (strcmp(argv[i], "--volatile") == 0)
			is_volatile = true;
		else
			return 2;
	}
	lock_fd = acquire_lock();
	if (lock_fd < 0) {
		perror(cfg_lock_file());
		return 1;
	}
	fd = open_overlay_dev(O_RDWR);
	if (fd < 0) {
		perror("open overlay device");
		close(lock_fd);
		return 1;
	}
	ret = ioctl(fd, S31_OVERLAY_IOC_REMOVE_ALL);
	if (ret < 0) {
		perror("remove-all");
		close(fd);
		close(lock_fd);
		return 1;
	}
	close(fd);

	if (write_manifest(cfg_current_file(), empty, 0, 0644) < 0) {
		perror(cfg_current_file());
		close(lock_fd);
		return 1;
	}
	if (!is_volatile && write_manifest(cfg_persist_file(), empty, 0, 0644) < 0) {
		perror(cfg_persist_file());
		close(lock_fd);
		return 1;
	}
	close(lock_fd);
	return 0;
}

static int cmd_replay(void)
{
	struct manifest_entry entries[S31_OVERLAY_MAX_ACTIVE];
	size_t count = 0;
	int lock_fd, failed = 0;

	lock_fd = acquire_lock();
	if (lock_fd < 0) {
		perror(cfg_lock_file());
		return 1;
	}
	if (read_manifest(cfg_persist_file(), entries, &count) < 0) {
		perror(cfg_persist_file());
		close(lock_fd);
		return 1;
	}
	for (size_t i = 0; i < count; i++) {
		char copy[MAX_LINE_LEN];
		char *argv_buf[MAX_ARGS + 2];
		int nargs = 0;
		char *save = NULL, *tok;

		snprintf(copy, sizeof(copy), "%s", entries[i].line);
		tok = strtok_r(copy, " \t", &save);
		if (!tok)
			continue;
		while (tok && nargs < MAX_ARGS + 1) {
			argv_buf[nargs++] = tok;
			tok = strtok_r(NULL, " \t", &save);
		}
		struct kv_pair pairs[MAX_ARGS];
		int npairs = 0;
		bool dummy_vol = false;
		if (parse_kv_args(nargs, argv_buf, 1, &npairs, pairs, &dummy_vol) < 0 ||
		    apply_internal(argv_buf[0], npairs, pairs, true) != 0) {
			fprintf(stderr, "esp32-overlay: replay failed for '%s'\n",
				entries[i].line);
			failed = 1;
		}
	}
	close(lock_fd);
	return failed;
}

static void usage(void)
{
	fputs("Usage: esp32-overlay list\n"
	      "       esp32-overlay status\n"
	      "       esp32-overlay inspect NAME\n"
	      "       esp32-overlay apply NAME [KEY=VALUE ...] [--volatile]\n"
	      "       esp32-overlay remove NAME [--volatile]\n"
	      "       esp32-overlay remove-all [--volatile]\n"
	      "       esp32-overlay replay\n",
	      stderr);
}

int main(int argc, char **argv)
{
	const char *cmd;

	if (argc < 2) {
		usage();
		return 2;
	}
	cmd = argv[1];
	if (strcmp(cmd, "list") == 0 && argc == 2)
		return cmd_list();
	if (strcmp(cmd, "status") == 0 && argc == 2)
		return cmd_status();
	if (strcmp(cmd, "inspect") == 0 && argc == 3)
		return cmd_inspect(argv[2]);
	if (strcmp(cmd, "apply") == 0 && argc >= 3)
		return cmd_apply(argc, argv);
	if (strcmp(cmd, "remove") == 0 && argc >= 3)
		return cmd_remove(argc, argv);
	if (strcmp(cmd, "remove-all") == 0 && argc >= 2)
		return cmd_remove_all(argc, argv);
	if (strcmp(cmd, "replay") == 0 && argc == 2)
		return cmd_replay();
	usage();
	return 2;
}
