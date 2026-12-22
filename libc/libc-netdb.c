// The resolver constants of bionic come from BSD, and most of them have another value in the host netdb.h.
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

int bionic_bindresvport(int fd, struct sockaddr_in *address)
{
	static int next_port;
	struct sockaddr_in any = { .sin_family = AF_INET };
	if (!address)
		address = &any;
	if (address->sin_family != AF_INET) {
		errno = EPFNOSUPPORT;
		return -1;
	}

	enum { FIRST = 600, LAST = IPPORT_RESERVED - 1, COUNT = LAST - FIRST + 1 };
	if (!next_port)
		next_port = getpid() % COUNT;
	for (int i = 0; i < COUNT; i++) {
		address->sin_port = htons(FIRST + next_port);
		next_port = (next_port + 1) % COUNT;
		if (!bind(fd, (struct sockaddr *)address, sizeof(*address)))
			return 0;
		if (errno != EADDRINUSE)
			return -1;
	}
	return -1;
}

#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))

enum {
	BIONIC_EAI_ADDRFAMILY = 1, BIONIC_EAI_AGAIN, BIONIC_EAI_BADFLAGS, BIONIC_EAI_FAIL, BIONIC_EAI_FAMILY,
	BIONIC_EAI_MEMORY, BIONIC_EAI_NODATA, BIONIC_EAI_NONAME, BIONIC_EAI_SERVICE, BIONIC_EAI_SOCKTYPE,
	BIONIC_EAI_SYSTEM, BIONIC_EAI_BADHINTS, BIONIC_EAI_PROTOCOL, BIONIC_EAI_OVERFLOW, BIONIC_EAI_MAX
};

struct flag {
	int guest, host;
};

static const struct flag ai_flags[] = {
	{ 0x001, AI_PASSIVE },
	{ 0x002, AI_CANONNAME },
	{ 0x004, AI_NUMERICHOST },
	{ 0x008, AI_NUMERICSERV },
	{ 0x100, AI_ALL },
	{ 0x400, AI_ADDRCONFIG },
	{ 0x800, AI_V4MAPPED },
	{ 0x200, AI_V4MAPPED }, // AI_V4MAPPED_CFG
};

static const struct flag ni_flags[] = {
	{ 0x01, NI_NOFQDN },
	{ 0x02, NI_NUMERICHOST },
	{ 0x04, NI_NAMEREQD },
	{ 0x08, NI_NUMERICSERV },
	{ 0x10, NI_DGRAM },
	{ 0x20, 0 }, // NI_WITHSCOPEID, the host always adds the scope
};

static int flags_to_host(const struct flag *map, size_t count, int guest, int *host)
{
	*host = 0;
	for (size_t i = 0; i < count; i++) {
		if (guest & map[i].guest)
			*host |= map[i].host;
		guest &= ~map[i].guest;
	}
	return guest ? BIONIC_EAI_BADFLAGS : 0;
}

static int error_to_guest(int error)
{
	switch (error) {
	case 0: return 0;
	case EAI_BADFLAGS: return BIONIC_EAI_BADFLAGS;
	case EAI_NONAME: return BIONIC_EAI_NONAME;
	case EAI_AGAIN: return BIONIC_EAI_AGAIN;
	case EAI_FAMILY: return BIONIC_EAI_FAMILY;
	case EAI_SOCKTYPE: return BIONIC_EAI_SOCKTYPE;
	case EAI_SERVICE: return BIONIC_EAI_SERVICE;
	case EAI_MEMORY: return BIONIC_EAI_MEMORY;
	case EAI_SYSTEM: return BIONIC_EAI_SYSTEM;
	case EAI_OVERFLOW: return BIONIC_EAI_OVERFLOW;
#ifdef EAI_NODATA
	case EAI_NODATA: return BIONIC_EAI_NODATA;
#endif
#ifdef EAI_ADDRFAMILY
	case EAI_ADDRFAMILY: return BIONIC_EAI_ADDRFAMILY;
#endif
	default: return BIONIC_EAI_FAIL;
	}
}

/* position of ai_canonname and ai_addr are swapped between bionic and glibc/musl */
struct bionic_addrinfo {
	int ai_flags;
	int ai_family;
	int ai_socktype;
	int ai_protocol;
	socklen_t ai_addrlen;
	char *ai_canonname;
	struct sockaddr *ai_addr;
	struct bionic_addrinfo *ai_next;
};
_Static_assert(sizeof(struct bionic_addrinfo) == sizeof(struct addrinfo), "incompatible addrinfo size");
_Static_assert(offsetof(struct bionic_addrinfo, ai_next) == offsetof(struct addrinfo, ai_next), "incompatible ai_next");

int bionic_getaddrinfo(const char *hostname, const char *servname, const struct bionic_addrinfo *bionic_hints, struct bionic_addrinfo **res)
{
	struct addrinfo hints = {0}, *list;
	if (bionic_hints) {
		int error = flags_to_host(ai_flags, ARRAY_SIZE(ai_flags), bionic_hints->ai_flags, &hints.ai_flags);
		if (error)
			return error;
		hints.ai_family = bionic_hints->ai_family;
		hints.ai_socktype = bionic_hints->ai_socktype;
		hints.ai_protocol = bionic_hints->ai_protocol;
	}
	int error = getaddrinfo(hostname, servname, bionic_hints ? &hints : NULL, &list);
	if (error)
		return error_to_guest(error);

	for (struct addrinfo *it = list; it; it = it->ai_next) {
		struct addrinfo host = *it;
		struct bionic_addrinfo *guest = (struct bionic_addrinfo *)it;
		guest->ai_flags = bionic_hints ? bionic_hints->ai_flags : 0;
		guest->ai_canonname = host.ai_canonname;
		guest->ai_addr = host.ai_addr;
	}
	*res = (struct bionic_addrinfo *)list;
	return 0;
}

void bionic_freeaddrinfo(struct bionic_addrinfo *ai)
{
	for (struct bionic_addrinfo *it = ai; it; it = it->ai_next) {
		struct bionic_addrinfo guest = *it;
		struct addrinfo *host = (struct addrinfo *)it;
		host->ai_canonname = guest.ai_canonname;
		host->ai_addr = guest.ai_addr;
	}
	if (ai)
		freeaddrinfo((struct addrinfo *)ai);
}

int bionic_getnameinfo(const struct sockaddr *sa, socklen_t length, char *host, size_t host_size, char *service, size_t service_size, int flags)
{
	int host_flags;
	int error = flags_to_host(ni_flags, ARRAY_SIZE(ni_flags), flags, &host_flags);
	if (error)
		return error;
	return error_to_guest(getnameinfo(sa, length, host, host_size, service, service_size, host_flags));
}

const char *bionic_gai_strerror(int error)
{
	static const char *const messages[BIONIC_EAI_MAX] = {
		"Success",
		"Address family for hostname not supported",
		"Temporary failure in name resolution",
		"Invalid value for ai_flags",
		"Non-recoverable failure in name resolution",
		"ai_family not supported",
		"Memory allocation failure",
		"No address associated with hostname",
		"hostname nor servname provided, or not known",
		"servname not supported for ai_socktype",
		"ai_socktype not supported",
		"System error returned in errno",
		"Invalid value for hints",
		"Resolved protocol is unknown",
		"Argument buffer overflow",
	};
	return error >= 0 && error < BIONIC_EAI_MAX ? messages[error] : "Unknown error";
}

/* The host has one network, so a network number or a network context selects nothing. */

unsigned int bionic___res_randomid(void)
{
	uint16_t id = 0;
	syscall(SYS_getrandom, &id, sizeof(id), 0);
	return id;
}

int bionic_android_getaddrinfofornet(const char *hostname, const char *servname, const struct bionic_addrinfo *hints, unsigned netid, unsigned mark, struct bionic_addrinfo **res)
{
	return bionic_getaddrinfo(hostname, servname, hints, res);
}

int bionic_android_getaddrinfofornetcontext(const char *hostname, const char *servname, const struct bionic_addrinfo *hints, const void *context, struct bionic_addrinfo **res)
{
	return bionic_getaddrinfo(hostname, servname, hints, res);
}

struct hostent *bionic_android_gethostbynamefornet(const char *name, int family, unsigned netid, unsigned mark)
{
	return gethostbyname2(name, family);
}

struct hostent *bionic_android_gethostbynamefornetcontext(const char *name, int family, const void *context)
{
	return gethostbyname2(name, family);
}

struct hostent *bionic_android_gethostbyaddrfornet(const void *address, socklen_t length, int family, unsigned netid, unsigned mark)
{
	return gethostbyaddr(address, length, family);
}

struct hostent *bionic_android_gethostbyaddrfornetcontext(const void *address, socklen_t length, int family, const void *context)
{
	return gethostbyaddr(address, length, family);
}
