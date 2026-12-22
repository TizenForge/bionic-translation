#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

typedef int64_t time64_t;

static int64_t floor_div(int64_t a, int64_t b)
{
	return a / b - (a % b != 0 && (a < 0) != (b < 0));
}

static int64_t days_from_civil(int64_t year, int64_t month, int64_t day)
{
	year -= month <= 2;
	int64_t era = floor_div(year, 400);
	int64_t yoe = year - era * 400;
	int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + doe - 719468;
}

// Bionic has these only for 32-bit. All architectures get them, so the x86_64 test bed can test them.
time64_t bionic_timegm64(const struct tm *tm)
{
	int64_t month = tm->tm_mon;
	int64_t year = 1900 + (int64_t)tm->tm_year + floor_div(month, 12);
	month -= floor_div(month, 12) * 12;
	int64_t days = days_from_civil(year, month + 1, 1) + tm->tm_mday - 1;
	return days * 86400 + (int64_t)tm->tm_hour * 3600 + (int64_t)tm->tm_min * 60 + tm->tm_sec;
}

struct tm *bionic_gmtime64_r(const time64_t *time, struct tm *tm)
{
	int64_t days = floor_div(*time, 86400);
	int64_t rest = *time - days * 86400;
	int64_t z = days + 719468;
	int64_t era = floor_div(z, 146097);
	int64_t doe = z - era * 146097;
	int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	int64_t mp = (5 * doy + 2) / 153;
	int64_t month = mp < 10 ? mp + 3 : mp - 9;
	int64_t year = yoe + era * 400 + (month <= 2);
	int64_t year_day = days - days_from_civil(year, 1, 1);
	if (year - 1900 > INT32_MAX || year - 1900 < INT32_MIN)
		return NULL;
	tm->tm_sec = rest % 60;
	tm->tm_min = rest / 60 % 60;
	tm->tm_hour = rest / 3600;
	tm->tm_mday = doy - (153 * mp + 2) / 5 + 1;
	tm->tm_mon = month - 1;
	tm->tm_year = year - 1900;
	tm->tm_wday = (days % 7 + 11) % 7;
	tm->tm_yday = year_day;
	tm->tm_isdst = 0;
	tm->tm_gmtoff = 0;
	tm->tm_zone = "UTC";
	return tm;
}

struct tm *bionic_gmtime64(const time64_t *time)
{
	static struct tm result;
	return bionic_gmtime64_r(time, &result);
}

// The host time_t of 32-bit ARM ends in 2038. A time outside its range gets the UTC offset of the nearest time in the range.
static time_t clamp_time(time64_t time)
{
	time64_t lowest = sizeof(time_t) < 8 ? INT32_MIN : INT64_MIN;
	time64_t highest = sizeof(time_t) < 8 ? INT32_MAX : INT64_MAX;
	return time < lowest ? lowest : time > highest ? highest : time;
}

// bionic reads TZ for each call. glibc reads the zone file again if TZ is not set, so tzset runs only when TZ is or was set.
struct tm *bionic_localtime_r(const time_t *time, struct tm *tm)
{
	static int had_zone;
	int has_zone = getenv("TZ") != NULL;
	if (has_zone || __atomic_load_n(&had_zone, __ATOMIC_RELAXED)) {
		__atomic_store_n(&had_zone, has_zone, __ATOMIC_RELAXED);
		tzset();
	}
	return localtime_r(time, tm);
}

time_t bionic_mktime(struct tm *tm)
{
	int saved = errno;
	struct tm copy = *tm;
	time_t time = mktime(&copy);
	// bionic has no years above INT_MAX
	if (copy.tm_year > INT_MAX - 1900)
		time = -1;
	else
		*tm = copy;
	errno = time == -1 ? EOVERFLOW : saved;
	return time;
}

struct tm *bionic_localtime64_r(const time64_t *time, struct tm *tm)
{
	time_t clamped = clamp_time(*time);
	if (!bionic_localtime_r(&clamped, tm))
		return NULL;
	if (clamped == *time)
		return tm;
	long offset = tm->tm_gmtoff;
	int isdst = tm->tm_isdst;
	const char *zone = tm->tm_zone;
	time64_t local = *time + offset;
	if (!bionic_gmtime64_r(&local, tm))
		return NULL;
	tm->tm_gmtoff = offset;
	tm->tm_isdst = isdst;
	tm->tm_zone = zone;
	return tm;
}

time64_t bionic_mktime64(struct tm *tm)
{
	time64_t utc = bionic_timegm64(tm);
	if (clamp_time(utc - 86400) == utc - 86400 && clamp_time(utc + 86400) == utc + 86400)
		return bionic_mktime(tm);
	struct tm reference;
	time_t clamped = clamp_time(utc);
	if (!bionic_localtime_r(&clamped, &reference))
		return -1;
	time64_t time = utc - reference.tm_gmtoff;
	return bionic_localtime64_r(&time, tm) ? time : -1;
}

struct tm *bionic_localtime64(const time64_t *time)
{
	static struct tm result;
	return bionic_localtime64_r(time, &result);
}

char *bionic_asctime64_r(const struct tm *tm, char *buf)
{
	return asctime_r(tm, buf);
}

char *bionic_asctime64(const struct tm *tm)
{
	return asctime(tm);
}

char *bionic_ctime64_r(const time64_t *time, char *buf)
{
	struct tm tm;
	return bionic_localtime64_r(time, &tm) ? asctime_r(&tm, buf) : NULL;
}

char *bionic_ctime64(const time64_t *time)
{
	struct tm *tm = bionic_localtime64(time);
	return tm ? asctime(tm) : NULL;
}

time64_t bionic_timelocal64(struct tm *tm)
{
	return bionic_mktime64(tm);
}
