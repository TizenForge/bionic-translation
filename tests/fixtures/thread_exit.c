extern int __cxa_thread_atexit_impl(void (*func)(void *), void *arg, void *dso);

static int library_data;

static void destroy(void *arg)
{
	*(int *)arg += 1;
}

__attribute__((visibility("default"))) int register_thread_exit(int *count)
{
	return __cxa_thread_atexit_impl(destroy, count, &library_data);
}
