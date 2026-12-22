#include <ctype.h>
#include <errno.h>
#include <grp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

// Android names its users and groups by fixed rules. The users of the host are not visible to the guest.

static const struct android_id {
	unsigned id;
	const char *name;
} android_ids[] = {
	{ 0, "root" }, { 1, "daemon" }, { 2, "bin" }, { 1000, "system" }, { 1001, "radio" }, { 1002, "bluetooth" },
	{ 1003, "graphics" }, { 1004, "input" }, { 1005, "audio" }, { 1006, "camera" }, { 1007, "log" },
	{ 1008, "compass" }, { 1009, "mount" }, { 1010, "wifi" }, { 1011, "adb" }, { 1012, "install" },
	{ 1013, "media" }, { 1014, "dhcp" }, { 1015, "sdcard_rw" }, { 1016, "vpn" }, { 1017, "keystore" },
	{ 1018, "usb" }, { 1019, "drm" }, { 1020, "mdnsr" }, { 1021, "gps" }, { 1023, "media_rw" }, { 1024, "mtp" },
	{ 1026, "drmrpc" }, { 1027, "nfc" }, { 1028, "sdcard_r" }, { 1029, "clat" }, { 1030, "loop_radio" },
	{ 1031, "mediadrm" }, { 1032, "package_info" }, { 1033, "sdcard_pics" }, { 1034, "sdcard_av" },
	{ 1035, "sdcard_all" }, { 1036, "logd" }, { 1037, "shared_relro" }, { 1038, "dbus" }, { 1039, "tlsdate" },
	{ 1040, "mediaex" }, { 1041, "audioserver" }, { 1042, "metrics_coll" }, { 1043, "metricsd" },
	{ 1044, "webserv" }, { 1045, "debuggerd" }, { 1046, "mediacodec" }, { 1047, "cameraserver" },
	{ 1048, "firewall" }, { 1049, "trunks" }, { 1050, "nvram" }, { 1051, "dns" }, { 1052, "dns_tether" },
	{ 1053, "webview_zygote" }, { 1054, "vehicle_network" }, { 1055, "media_audio" }, { 1056, "media_video" },
	{ 1057, "media_image" }, { 1058, "tombstoned" }, { 1059, "media_obb" }, { 1060, "ese" },
	{ 1061, "ota_update" }, { 1062, "automotive_evs" }, { 1063, "lowpan" }, { 1064, "hsm" },
	{ 1065, "reserved_disk" }, { 1066, "statsd" }, { 1067, "incidentd" }, { 1068, "secure_element" },
	{ 1069, "lmkd" }, { 1070, "llkd" }, { 1071, "iorapd" }, { 1072, "gpu_service" }, { 1073, "network_stack" },
	{ 1074, "gsid" }, { 1075, "fsverity_cert" }, { 1076, "credstore" }, { 1077, "external_storage" },
	{ 1078, "ext_data_rw" }, { 1079, "ext_obb_rw" }, { 1080, "context_hub" }, { 1081, "virtmanager" },
	{ 1082, "artd" }, { 1083, "uwb" }, { 2000, "shell" }, { 2001, "cache" }, { 2002, "diag" },
	{ 3001, "net_bt_admin" }, { 3002, "net_bt" }, { 3003, "inet" }, { 3004, "net_raw" }, { 3005, "net_admin" },
	{ 3006, "net_bw_stats" }, { 3007, "net_bw_acct" }, { 3009, "readproc" }, { 3010, "wakelock" },
	{ 3011, "uhid" }, { 9997, "everybody" }, { 9998, "misc" }, { 9999, "nobody" }, { 65534, "overflowuid" },
};
#define ID_COUNT (int)(sizeof(android_ids) / sizeof(android_ids[0]))

enum {
	OEM_START = 2900, OEM_END = 2999,
	OEM_2_START = 5000, OEM_2_END = 5999,
	APP_START = 10000, APP_END = 19999,
	CACHE_START = 20000, EXT_START = 30000, EXT_CACHE_START = 40000,
	SHARED_START = 50000, SHARED_END = 59999,
	OVERFLOW_ID = 65534,
	ISOLATED_START = 90000, ISOLATED_END = 99999,
	USER_OFFSET = 100000,
};

// The 32-bit passwd of Bionic has no pw_gecos.
struct bionic_passwd {
	char *pw_name, *pw_passwd;
	uid_t pw_uid;
	gid_t pw_gid;
#ifdef __LP64__
	char *pw_gecos;
#endif
	char *pw_dir, *pw_shell;
};

struct names {
	char *members[2];
	char name[32];
};

static const struct android_id *platform_id(unsigned id)
{
	for (int i = 0; i < ID_COUNT; i++) {
		if (android_ids[i].id == id)
			return &android_ids[i];
	}
	return NULL;
}

// The package manager knows only these platform ids for the other users.
static bool secondary_user_has(unsigned id)
{
	switch (id) {
	case 1000: // system
	case 1001: // radio
	case 1002: // bluetooth
	case 1007: // log
	case 1027: // nfc
	case 1068: // secure_element
	case 1073: // network_stack
	case 2000: // shell
		return true;
	}
	return false;
}

static bool is_oem(unsigned id)
{
	return (id >= OEM_START && id <= OEM_END) || (id >= OEM_2_START && id <= OEM_2_END);
}

static bool name_of(unsigned id, bool is_group, char *name, size_t size)
{
	const struct android_id *platform = platform_id(id);
	unsigned user = id / USER_OFFSET, app = id % USER_OFFSET;
	if (platform)
		snprintf(name, size, "%s", platform->name);
	else if (is_oem(id))
		snprintf(name, size, "oem_%u", id);
	else if (id < APP_START || app == OVERFLOW_ID)
		return false;
	else if (app < APP_START && secondary_user_has(app))
		snprintf(name, size, "u%u_%s", user, platform_id(app)->name);
	else if (app >= APP_START && app <= APP_END)
		snprintf(name, size, "u%u_a%u", user, app - APP_START);
	else if (app >= ISOLATED_START)
		snprintf(name, size, "u%u_i%u", user, app - ISOLATED_START);
	else if (is_group && app >= CACHE_START && app < SHARED_START)
		snprintf(name, size, "u%u_a%u%s", user, app % 10000,
		         app < EXT_START ? "_cache" : app < EXT_CACHE_START ? "_ext" : "_ext_cache");
	else if (is_group && id >= SHARED_START && id <= SHARED_END)
		snprintf(name, size, "all_a%u", id - SHARED_START);
	else
		return false;
	return true;
}

static bool parse_number(const char **s, unsigned limit, unsigned *number)
{
	*number = 0;
	if (!isdigit(**s))
		return false;
	for (; isdigit(**s); ++*s) {
		*number = *number * 10 + (**s - '0');
		if (*number > limit)
			return false;
	}
	return true;
}

static bool id_of(const char *name, bool is_group, unsigned *id)
{
	for (int i = 0; i < ID_COUNT; i++) {
		if (!strcmp(android_ids[i].name, name)) {
			*id = android_ids[i].id;
			return true;
		}
	}

	const char *s = name;
	unsigned user, app;
	if (!strncmp(s, "oem_", 4)) {
		s += 4;
		return parse_number(&s, OEM_2_END, id) && !*s && is_oem(*id);
	}
	if (is_group && !strncmp(s, "all_a", 5)) {
		s += 5;
		if (!parse_number(&s, SHARED_END - SHARED_START, &app) || *s)
			return false;
		*id = SHARED_START + app;
		return true;
	}
	if (*s++ != 'u' || !parse_number(&s, 1000, &user) || *s++ != '_')
		return false;

	if (s[0] == 'i' && isdigit(s[1])) {
		s++;
		if (!parse_number(&s, ISOLATED_END - ISOLATED_START, &app) || *s)
			return false;
		app += ISOLATED_START;
	} else if (s[0] == 'a' && isdigit(s[1])) {
		s++;
		if (!parse_number(&s, APP_END - APP_START, &app))
			return false;
		if (!*s)
			app += APP_START;
		else if (is_group && !strcmp(s, "_cache"))
			app += CACHE_START;
		else if (is_group && !strcmp(s, "_ext"))
			app += EXT_START;
		else if (is_group && !strcmp(s, "_ext_cache"))
			app += EXT_CACHE_START;
		else
			return false;
	} else {
		int i = 0;
		while (i < ID_COUNT && strcmp(android_ids[i].name, s))
			i++;
		if (i == ID_COUNT || !secondary_user_has(android_ids[i].id))
			return false;
		app = android_ids[i].id;
	}
	*id = user * USER_OFFSET + app;
	return true;
}

static struct bionic_passwd *fill_user(unsigned id, struct bionic_passwd *user, struct names *names)
{
	if (!name_of(id, false, names->name, sizeof(names->name))) {
		errno = ENOENT;
		return NULL;
	}
	*user = (struct bionic_passwd){
		.pw_name = names->name,
		.pw_uid = id,
		.pw_gid = id,
		.pw_dir = id % USER_OFFSET < APP_START || id == OVERFLOW_ID ? "/" : "/data",
		.pw_shell = "/bin/sh",
	};
	return user;
}

static struct group *fill_group(unsigned id, struct group *group, struct names *names)
{
	if (!name_of(id, true, names->name, sizeof(names->name))) {
		errno = ENOENT;
		return NULL;
	}
	names->members[0] = names->name;
	names->members[1] = NULL;
	*group = (struct group){ .gr_name = names->name, .gr_gid = id, .gr_mem = names->members };
	return group;
}

static __thread struct bionic_passwd user_result;
static __thread struct group group_result;
static __thread struct names user_names, group_names;
static __thread unsigned next_user, next_group;

#define LOOKUP(type, kind, by_name, by_id, is_group) \
	type *bionic_##by_id(unsigned id) \
	{ \
		return fill_##kind(id, &kind##_result, &kind##_names); \
	} \
	type *bionic_##by_name(const char *name) \
	{ \
		unsigned id; \
		if (!id_of(name, is_group, &id)) { \
			errno = ENOENT; \
			return NULL; \
		} \
		return bionic_##by_id(id); \
	} \
	int bionic_##by_id##_r(unsigned id, type *entry, char *buf, size_t size, type **result) \
	{ \
		int saved = errno; \
		size_t padding = -(uintptr_t)buf % _Alignof(struct names); \
		*result = NULL; \
		if (size < padding + sizeof(struct names)) \
			return ERANGE; \
		*result = fill_##kind(id, entry, (struct names *)(buf + padding)); \
		errno = saved; \
		return *result ? 0 : ENOENT; \
	} \
	int bionic_##by_name##_r(const char *name, type *entry, char *buf, size_t size, type **result) \
	{ \
		unsigned id; \
		*result = NULL; \
		return id_of(name, is_group, &id) ? bionic_##by_id##_r(id, entry, buf, size, result) : ENOENT; \
	}
LOOKUP(struct bionic_passwd, user, getpwnam, getpwuid, false)
LOOKUP(struct group, group, getgrnam, getgrgid, true)

// The order is the platform table, the OEM ranges and the applications of the first user.
static bool next_id(unsigned *position, bool is_group, unsigned *id)
{
	char name[32];
	if (*position < ID_COUNT) {
		*id = android_ids[(*position)++].id;
		return true;
	}
	for (unsigned i = *position - ID_COUNT; i < USER_OFFSET; i++) {
		if ((is_oem(i) || i >= APP_START) && i != OVERFLOW_ID && name_of(i, is_group, name, sizeof(name))) {
			*position = ID_COUNT + i + 1;
			*id = i;
			return true;
		}
	}
	*position = ID_COUNT + USER_OFFSET;
	return false;
}

struct bionic_passwd *bionic_getpwent(void)
{
	unsigned id;
	return next_id(&next_user, false, &id) ? bionic_getpwuid(id) : NULL;
}

struct group *bionic_getgrent(void)
{
	unsigned id;
	return next_id(&next_group, true, &id) ? bionic_getgrgid(id) : NULL;
}

void bionic_setpwent(void)
{
	next_user = 0;
}

void bionic_endpwent(void)
{
	next_user = 0;
}

void bionic_setgrent(void)
{
	next_group = 0;
}

void bionic_endgrent(void)
{
	next_group = 0;
}

// On Android, a user is a member of only one group.
int bionic_getgrouplist(const char *user, gid_t group, gid_t *groups, int *count)
{
	(void)user;
	bool fits = *count >= 1;
	*count = 1;
	if (!fits)
		return -1;
	groups[0] = group;
	return 1;
}

char *bionic_getlogin(void)
{
	struct bionic_passwd *user = bionic_getpwuid(getuid());
	return user ? user->pw_name : NULL;
}

int bionic_getlogin_r(char *buf, size_t size)
{
	const char *login = bionic_getlogin();
	if (!login)
		return errno;
	if (strlen(login) >= size)
		return ERANGE;
	strcpy(buf, login);
	return 0;
}

// The functions of the host change all threads of the process. The functions of bionic change only the calling thread.
#ifdef SYS_setuid32
#define SET_IDS(name, ...) syscall(SYS_##name##32, __VA_ARGS__)
#else
#define SET_IDS(name, ...) syscall(SYS_##name, __VA_ARGS__)
#endif

int bionic_setuid(uid_t user)
{
	return SET_IDS(setuid, user);
}

int bionic_setgid(gid_t group)
{
	return SET_IDS(setgid, group);
}

int bionic_setreuid(uid_t real, uid_t effective)
{
	return SET_IDS(setreuid, real, effective);
}

int bionic_setregid(gid_t real, gid_t effective)
{
	return SET_IDS(setregid, real, effective);
}

int bionic_setresuid(uid_t real, uid_t effective, uid_t saved)
{
	return SET_IDS(setresuid, real, effective, saved);
}

int bionic_setresgid(gid_t real, gid_t effective, gid_t saved)
{
	return SET_IDS(setresgid, real, effective, saved);
}

int bionic_seteuid(uid_t effective)
{
	return bionic_setresuid(-1, effective, -1);
}

int bionic_setegid(gid_t effective)
{
	return bionic_setresgid(-1, effective, -1);
}

int bionic_setgroups(size_t count, const gid_t *groups)
{
	return SET_IDS(setgroups, count, groups);
}

int bionic_initgroups(const char *user, gid_t group)
{
	(void)user;
	return bionic_setgroups(1, &group);
}
