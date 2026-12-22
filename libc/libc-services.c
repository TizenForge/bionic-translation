// Bionic has the table of services in the library, and the system does not need /etc/services.
#include <arpa/inet.h>
#include <netdb.h>
#include <string.h>

#include "services.h"

static __thread struct {
	const char *next;
	struct servent entry;
	char *aliases[4];
	char text[64];
} state;

static char *take_name(const char **p, char **text)
{
	char *name = *text;
	size_t length = (unsigned char)*(*p)++;
	memcpy(name, *p, length);
	name[length] = 0;
	*text += length + 1;
	*p += length;
	return name;
}

struct servent *bionic_getservent(void)
{
	const char *p = state.next ? state.next : _services;
	if (!*p)
		return NULL;

	char *text = state.text;
	state.entry.s_name = take_name(&p, &text);
	state.entry.s_port = htons((unsigned char)p[0] << 8 | (unsigned char)p[1]);
	state.entry.s_proto = p[2] == 't' ? "tcp" : "udp";
	size_t count = p[3];
	p += 4;
	for (size_t i = 0; i < count; i++)
		state.aliases[i] = take_name(&p, &text);
	state.aliases[count] = NULL;
	state.entry.s_aliases = state.aliases;
	state.next = p;
	return &state.entry;
}

void bionic_endservent(void)
{
	state.next = NULL;
}

void bionic_setservent(int stay_open)
{
	(void)stay_open;
	bionic_endservent();
}

static struct servent *find_service(const char *name, int port, const char *protocol)
{
	const char *next = state.next;
	state.next = NULL;
	struct servent *entry;
	while ((entry = bionic_getservent()))
		if ((name ? !strcmp(entry->s_name, name) : entry->s_port == port) && (!protocol || !strcmp(entry->s_proto, protocol)))
			break;
	state.next = next;
	return entry;
}

struct servent *bionic_getservbyname(const char *name, const char *protocol)
{
	return find_service(name, 0, protocol);
}

struct servent *bionic_getservbyport(int port, const char *protocol)
{
	return find_service(NULL, port, protocol);
}
