void *dlopen(const char *path, int flags);
void *dlsym(void *handle, const char *name);
static void *volatile result;

/* The linker finds the caller with the return address, so these calls must not be tail calls. */
void *guest_dlopen(const char *path, int flags)
{
	result = dlopen(path, flags);
	return result;
}

void *guest_dlsym(void *handle, const char *name)
{
	result = dlsym(handle, name);
	return result;
}
