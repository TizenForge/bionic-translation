// The values of Android 12. Most of them are constants there, and the host has other limits and more options.
#include <errno.h>
#include <limits.h>
#include <sys/resource.h>
#include <unistd.h>

static long limit_of(int resource)
{
	struct rlimit limit;
	return getrlimit(resource, &limit) || limit.rlim_cur == RLIM_INFINITY ? -1 : (long)limit.rlim_cur;
}

static long arg_max(void)
{
	struct rlimit limit;
	if (getrlimit(RLIMIT_STACK, &limit))
		return 131072;
	rlim_t size = limit.rlim_cur / 4;
	if (size > 6 * 1024 * 1024)
		size = 6 * 1024 * 1024;
	return size > 131072 ? (long)size : 131072;
}

long bionic_sysconf(int name)
{
	switch (name) {
	case 0x0000: return arg_max(); // _SC_ARG_MAX
	case 0x0001: return 99; // _SC_BC_BASE_MAX
	case 0x0002: return 2048; // _SC_BC_DIM_MAX
	case 0x0003: return 99; // _SC_BC_SCALE_MAX
	case 0x0004: return 1000; // _SC_BC_STRING_MAX
	case 0x0005: return limit_of(RLIMIT_NPROC); // _SC_CHILD_MAX
	case 0x0006: return sysconf(_SC_CLK_TCK);
	case 0x0007: return 2; // _SC_COLL_WEIGHTS_MAX
	case 0x0008: return 32; // _SC_EXPR_NEST_MAX
	case 0x0009: return 2048; // _SC_LINE_MAX
	case 0x000a: return 65536; // _SC_NGROUPS_MAX
	case 0x000b: return limit_of(RLIMIT_NOFILE); // _SC_OPEN_MAX
	case 0x000c: return 128; // _SC_PASS_MAX
	case 0x000d: return 200809; // _SC_2_C_BIND
	case 0x000e: return -1; // _SC_2_C_DEV
	case 0x0010: return 200809; // _SC_2_CHAR_TERM
	case 0x0011: return -1; // _SC_2_FORT_DEV
	case 0x0012: return -1; // _SC_2_FORT_RUN
	case 0x0013: return -1; // _SC_2_LOCALEDEF
	case 0x0014: return -1; // _SC_2_SW_DEV
	case 0x0015: return -1; // _SC_2_UPE
	case 0x0016: return 200809; // _SC_2_VERSION
	case 0x0017: return 200809; // _SC_JOB_CONTROL
	case 0x0018: return 1; // _SC_SAVED_IDS
	case 0x0019: return 200809; // _SC_VERSION
	case 0x001a: return 255; // _SC_RE_DUP_MAX
	case 0x001b: return 20; // _SC_STREAM_MAX
	case 0x001c: return 6; // _SC_TZNAME_MAX
	case 0x001d: return -1; // _SC_XOPEN_CRYPT
	case 0x001e: return 1; // _SC_XOPEN_ENH_I18N
	case 0x001f: return 1; // _SC_XOPEN_SHM
	case 0x0020: return 700; // _SC_XOPEN_VERSION
	case 0x0022: return 1; // _SC_XOPEN_REALTIME
	case 0x0023: return 1; // _SC_XOPEN_REALTIME_THREADS
	case 0x0024: return -1; // _SC_XOPEN_LEGACY
	case 0x0025: return LONG_MAX; // _SC_ATEXIT_MAX
	case 0x0026: return 1024; // _SC_IOV_MAX
	case 0x0027: return sysconf(_SC_PAGESIZE);
	case 0x0028: return sysconf(_SC_PAGE_SIZE);
	case 0x0029: return 1; // _SC_XOPEN_UNIX
	case 0x002e: return 2; // _SC_AIO_LISTIO_MAX
	case 0x002f: return 1; // _SC_AIO_MAX
	case 0x0030: return 0; // _SC_AIO_PRIO_DELTA_MAX
	case 0x0031: return 2147483647; // _SC_DELAYTIMER_MAX
	case 0x0032: return 8; // _SC_MQ_OPEN_MAX
	case 0x0033: return 32; // _SC_MQ_PRIO_MAX
	case 0x0034: return 32; // _SC_RTSIG_MAX
	case 0x0035: return 256; // _SC_SEM_NSEMS_MAX
	case 0x0036: return 1073741823; // _SC_SEM_VALUE_MAX
	case 0x0037: return 32; // _SC_SIGQUEUE_MAX
	case 0x0038: return 32; // _SC_TIMER_MAX
	case 0x0039: return -1; // _SC_ASYNCHRONOUS_IO
	case 0x003a: return 200809; // _SC_FSYNC
	case 0x003b: return 200809; // _SC_MAPPED_FILES
	case 0x003c: return 200809; // _SC_MEMLOCK
	case 0x003d: return 200809; // _SC_MEMLOCK_RANGE
	case 0x003e: return 200809; // _SC_MEMORY_PROTECTION
	case 0x003f: return -1; // _SC_MESSAGE_PASSING
	case 0x0040: return -1; // _SC_PRIORITIZED_IO
	case 0x0041: return 200809; // _SC_PRIORITY_SCHEDULING
	case 0x0042: return 200809; // _SC_REALTIME_SIGNALS
	case 0x0043: return 200809; // _SC_SEMAPHORES
	case 0x0044: return -1; // _SC_SHARED_MEMORY_OBJECTS
	case 0x0045: return 200809; // _SC_SYNCHRONIZED_IO
	case 0x0046: return 200809; // _SC_TIMERS
	case 0x0047: return 1024; // _SC_GETGR_R_SIZE_MAX
	case 0x0048: return 1024; // _SC_GETPW_R_SIZE_MAX
	case 0x0049: return 256; // _SC_LOGIN_NAME_MAX
	case 0x004a: return 4; // _SC_THREAD_DESTRUCTOR_ITERATIONS
	case 0x004b: return 128; // _SC_THREAD_KEYS_MAX
	case 0x004c: return sizeof(long) == 4 ? 8192 : 16384; // _SC_THREAD_STACK_MIN
	case 0x004d: return -1; // _SC_THREAD_THREADS_MAX
	case 0x004e: return 32; // _SC_TTY_NAME_MAX
	case 0x004f: return 200809; // _SC_THREADS
	case 0x0050: return 200809; // _SC_THREAD_ATTR_STACKADDR
	case 0x0051: return 200809; // _SC_THREAD_ATTR_STACKSIZE
	case 0x0052: return 200809; // _SC_THREAD_PRIORITY_SCHEDULING
	case 0x0053: return -1; // _SC_THREAD_PRIO_INHERIT
	case 0x0054: return -1; // _SC_THREAD_PRIO_PROTECT
	case 0x0055: return 200809; // _SC_THREAD_SAFE_FUNCTIONS
	case 0x0060: return sysconf(_SC_NPROCESSORS_CONF);
	case 0x0061: return sysconf(_SC_NPROCESSORS_ONLN);
	case 0x0062: return sysconf(_SC_PHYS_PAGES);
	case 0x0063: return sysconf(_SC_AVPHYS_PAGES);
	case 0x0064: return 200809; // _SC_MONOTONIC_CLOCK
	case 0x0065: return -1; // _SC_2_PBS
	case 0x0066: return -1; // _SC_2_PBS_ACCOUNTING
	case 0x0067: return -1; // _SC_2_PBS_CHECKPOINT
	case 0x0068: return -1; // _SC_2_PBS_LOCATE
	case 0x0069: return -1; // _SC_2_PBS_MESSAGE
	case 0x006a: return -1; // _SC_2_PBS_TRACK
	case 0x006b: return 200809; // _SC_ADVISORY_INFO
	case 0x006c: return 200809; // _SC_BARRIERS
	case 0x006d: return 200809; // _SC_CLOCK_SELECTION
	case 0x006e: return 200809; // _SC_CPUTIME
	case 0x006f: return 255; // _SC_HOST_NAME_MAX
	case 0x0070: return 200809; // _SC_IPV6
	case 0x0071: return 200809; // _SC_RAW_SOCKETS
	case 0x0072: return 200809; // _SC_READER_WRITER_LOCKS
	case 0x0073: return 1; // _SC_REGEXP
	case 0x0074: return 1; // _SC_SHELL
	case 0x0075: return 200809; // _SC_SPAWN
	case 0x0076: return 200809; // _SC_SPIN_LOCKS
	case 0x0077: return -1; // _SC_SPORADIC_SERVER
	case 0x0078: return -1; // _SC_SS_REPL_MAX
	case 0x0079: return 8; // _SC_SYMLOOP_MAX
	case 0x007a: return 200809; // _SC_THREAD_CPUTIME
	case 0x007b: return 200809; // _SC_THREAD_PROCESS_SHARED
	case 0x007c: return -1; // _SC_THREAD_ROBUST_PRIO_INHERIT
	case 0x007d: return -1; // _SC_THREAD_ROBUST_PRIO_PROTECT
	case 0x007e: return -1; // _SC_THREAD_SPORADIC_SERVER
	case 0x007f: return 200809; // _SC_TIMEOUTS
	case 0x0080: return -1; // _SC_TRACE
	case 0x0081: return -1; // _SC_TRACE_EVENT_FILTER
	case 0x0082: return -1; // _SC_TRACE_EVENT_NAME_MAX
	case 0x0083: return -1; // _SC_TRACE_INHERIT
	case 0x0084: return -1; // _SC_TRACE_LOG
	case 0x0085: return -1; // _SC_TRACE_NAME_MAX
	case 0x0086: return -1; // _SC_TRACE_SYS_MAX
	case 0x0087: return -1; // _SC_TRACE_USER_EVENT_MAX
	case 0x0088: return -1; // _SC_TYPED_MEMORY_OBJECTS
	case 0x0089: return sizeof(long) == 4 ? 1 : -1; // _SC_V7_ILP32_OFF32
	case 0x008a: return -1; // _SC_V7_ILP32_OFFBIG
	case 0x008b: return sizeof(long) == 4 ? -1 : 1; // _SC_V7_LP64_OFF64
	case 0x008c: return sizeof(long) == 4 ? -1 : 1; // _SC_V7_LPBIG_OFFBIG
	case 0x008d: return -1; // _SC_XOPEN_STREAMS
	case 0x008e: return -1; // _SC_XOPEN_UUCP
	case 0x008f: return 0; // _SC_LEVEL1_ICACHE_SIZE
	case 0x0090: return 0; // _SC_LEVEL1_ICACHE_ASSOC
	case 0x0091: return 0; // _SC_LEVEL1_ICACHE_LINESIZE
	case 0x0092: return 0; // _SC_LEVEL1_DCACHE_SIZE
	case 0x0093: return 0; // _SC_LEVEL1_DCACHE_ASSOC
	case 0x0094: return 0; // _SC_LEVEL1_DCACHE_LINESIZE
	case 0x0095: return 0; // _SC_LEVEL2_CACHE_SIZE
	case 0x0096: return 0; // _SC_LEVEL2_CACHE_ASSOC
	case 0x0097: return 0; // _SC_LEVEL2_CACHE_LINESIZE
	case 0x0098: return 0; // _SC_LEVEL3_CACHE_SIZE
	case 0x0099: return 0; // _SC_LEVEL3_CACHE_ASSOC
	case 0x009a: return 0; // _SC_LEVEL3_CACHE_LINESIZE
	case 0x009b: return 0; // _SC_LEVEL4_CACHE_SIZE
	case 0x009c: return 0; // _SC_LEVEL4_CACHE_ASSOC
	case 0x009d: return 0; // _SC_LEVEL4_CACHE_LINESIZE
	default:
		errno = EINVAL;
		return -1;
	}
}
