// Changes a printf format of the guest into a format of the host. libc-stdio.c includes this file for char and for wchar_t.

struct NAME(specification) {
	const CHAR *modifier, *conversion;
	int width, precision; // NO_VALUE, FROM_ARGUMENT or the value
	bool left, overflow;
};

static int NAME(number)(const CHAR **s, bool *overflow)
{
	long long value = 0;
	for (; **s >= '0' && **s <= '9'; ++*s) {
		value = value * 10 + (**s - '0');
		if (value > INT_MAX) {
			*overflow = true;
			value = INT_MAX;
		}
	}
	return value;
}

static int NAME(field)(const CHAR **s, bool *overflow)
{
	if (**s != '*')
		return NAME(number)(s, overflow);
	++*s;
	return FROM_ARGUMENT;
}

static struct NAME(specification) NAME(parse)(const CHAR *s)
{
	struct NAME(specification) result = {.width = NO_VALUE, .precision = NO_VALUE};
	for (s++; is_one_of(*s, "#0- +'"); s++)
		result.left |= *s == '-';
	if (is_one_of(*s, "*123456789"))
		result.width = NAME(field)(&s, &result.overflow);
	if (*s == '.') {
		s++;
		result.precision = NAME(field)(&s, &result.overflow);
	}
	result.modifier = s;
	while (is_one_of(*s, "hlLjztq"))
		s++;
	result.conversion = s;
	return result;
}

static unsigned NAME(examine)(const CHAR *format)
{
	unsigned found = 0;
	for (const CHAR *s = format; *s; s++) {
		if (*s != '%')
			continue;
		const CHAR *start = s++;
		bool precision = false, is_long = false;
		for (; is_one_of(*s, "#0- +'*.$123456789hlLjztq"); s++) {
			precision |= *s == '.';
			is_long |= *s == 'l';
			if (*s == '\'')
				found |= HAS_LOCALE;
			if (*s == '$')
				found |= HAS_POSITION;
			if (*s == 'L')
				found |= HAS_LONG_DOUBLE;
		}
		if (*s == 'n')
			fortify_fatal("%%n not allowed on Android");
		if (sizeof(CHAR) > 1 || (is_one_of(*s, "cs") ? is_long : !is_one_of(*s, "diouxXp%")))
			found |= HAS_LOCALE;
		if (*s == 'p' && s == start + 1)
			found |= HAS_POINTER;
		if (precision && is_one_of(*s, "sS"))
			found |= HAS_LIMITED_STRING;
		if (!*s)
			break;
	}
	return found;
}

// Android writes a null pointer as "0x0" where glibc writes "(nil)".
static CHAR *NAME(replace_pointers)(const CHAR *format, CHAR *local, size_t local_size)
{
	size_t size = 1;
	for (const CHAR *s = format; *s; s++)
		size += s[0] == '%' && s[1] == 'p' ? 4 : 1;
	CHAR *copy = size <= local_size ? local : malloc(size * sizeof(*copy)), *d = copy;
	if (!copy)
		return NULL;
	for (const CHAR *s = format; *s; s++) {
		if (s[0] == '%' && s[1] == 'p') {
			for (const char *p = "0x%lx"; *p; p++)
				*d++ = *p;
			s++;
		} else {
			if (s[0] == '%' && s[1] == '%')
				*d++ = *s++;
			*d++ = *s;
		}
	}
	*d = 0;
	return copy;
}

static void NAME(write_part)(FILE *output, const CHAR *start, const CHAR *end, va_list ap)
{
	size_t length = end - start;
	CHAR *part = malloc((length + 1) * sizeof(*part));
	if (!part)
		return;
	memcpy(part, start, length * sizeof(*part));
	part[length] = 0;
	VPRINT(output, part, ap);
	free(part);
}

#ifdef QUAD_LONG_DOUBLE
static void NAME(write_long_double)(FILE *output, const CHAR *flags, char conversion, bool left, int width, int precision, __float128 value)
{
	char format[32], prefix[4] = {0}, *p = prefix;
	char sign = 0;
	bool zeros = false;
	for (; is_one_of(*flags, "#0- +'"); flags++) {
		if (*flags == '+' || (*flags == ' ' && !sign))
			sign = *flags;
		zeros |= *flags == '0';
	}
	if (precision >= 0)
		snprintf(format, sizeof(format), "%%.%d%c", precision, conversion);
	else
		snprintf(format, sizeof(format), "%%%c", conversion);
	int length = strfromf128(NULL, 0, format, value);
	char *text = malloc(length + 1), *number = text;
	if (!text)
		return;
	strfromf128(text, length + 1, format, value);
	if (*number == '-')
		sign = *number++;
	if (sign)
		*p++ = sign;
	if (is_one_of(number[1], "xX")) {
		*p++ = *number++;
		*p++ = *number++;
	}
	zeros &= !left && *number >= '0' && *number <= '9';
	int fill = width - (int)(strlen(prefix) + strlen(number));
	if (!left && !zeros && fill > 0)
		PRINT(output, TEXT("%*s"), fill, "");
	PRINT(output, TEXT("%s"), prefix);
	for (int i = 0; zeros && i < fill; i++)
		PRINT(output, TEXT("0"));
	PRINT(output, TEXT("%s"), number);
	if (left && fill > 0)
		PRINT(output, TEXT("%*s"), fill, "");
	free(text);
}
#endif

static CHAR *NAME(escape)(CHAR *text)
{
	size_t size = 1;
	for (const CHAR *s = text; *s; s++)
		size += *s == '%' ? 2 : 1;
	CHAR *result = malloc(size * sizeof(*result)), *d = result;
	for (const CHAR *s = text; result && *s; s++) {
		if (*s == '%')
			*d++ = '%';
		*d++ = *s;
	}
	if (result)
		*d = 0;
	return result;
}

// Writes the arguments into the format if the host cannot format one of them as Android does. Returns NULL for other arguments.
static CHAR *NAME(expand)(const CHAR *format, va_list ap, bool *overflow)
{
	va_list arguments, part_arguments;
	va_copy(arguments, ap);
	va_copy(part_arguments, ap);
	CHAR *text = NULL, *result = NULL;
	size_t size;
	FILE *output = NULL;
	const CHAR *part = format, *s = format;
	for (; *s; s++) {
		if (*s != '%')
			continue;
		struct NAME(specification) spec = NAME(parse)(s);
		const char conversion = *spec.conversion > 0 && *spec.conversion < 128 ? *spec.conversion : 0;
		if (spec.overflow) {
			*overflow = true;
			goto done;
		}
		if (spec.width == FROM_ARGUMENT)
			spec.width = va_arg(arguments, int);
		else if (spec.width == NO_VALUE)
			spec.width = 0;
		if (spec.precision == FROM_ARGUMENT)
			spec.precision = va_arg(arguments, int);
		if (spec.width < 0) {
			spec.left = true;
			spec.width = spec.width == INT_MIN ? INT_MAX : -spec.width;
		}

		bool is_long = *spec.modifier == 'l', is_string = false;
		const void *string = NULL;
		if (conversion == 's' || conversion == 'S') {
			is_long |= conversion == 'S';
			string = va_arg(arguments, const void *);
			is_string = string ? spec.precision > INT_MAX / 2 : spec.precision >= 0 && spec.precision < (int)strlen("(null)");
		} else if (is_one_of(conversion, "aAeEfFgG")) {
#ifdef QUAD_LONG_DOUBLE
			if (*spec.modifier == 'L') {
				__float128 value = va_arg(arguments, __float128);
				if (!output && !(output = OPEN(&text, &size)))
					goto done;
				NAME(write_part)(output, part, s, part_arguments);
				NAME(write_long_double)(output, s + 1, conversion, spec.left, spec.width, spec.precision, value);
				va_end(part_arguments);
				va_copy(part_arguments, arguments);
				part = spec.conversion + 1;
			} else
#endif
			if (*spec.modifier == 'L')
				va_arg(arguments, long double);
			else
				va_arg(arguments, double);
		} else if (conversion == 'p') {
			va_arg(arguments, void *);
		} else if (is_one_of(conversion, "diouxXcCDOU")) {
			if (is_one_of(*spec.modifier, "jqL") || (is_long && spec.modifier[1] == 'l'))
				va_arg(arguments, long long);
			else if (conversion != 'c' && (is_one_of(*spec.modifier, "ztl") || is_one_of(conversion, "DOU")))
				va_arg(arguments, long);
			else
				va_arg(arguments, int);
		} else if (conversion != '%' && conversion != 'm') {
			goto done;
		}

		if (is_string) {
			if (!output && !(output = OPEN(&text, &size)))
				goto done;
			NAME(write_part)(output, part, s, part_arguments);
			int width = spec.left ? -spec.width : spec.width;
			if (!string)
				PRINT(output, TEXT("%*.*s"), width, spec.precision, "(null)");
			else if (is_long)
				PRINT(output, TEXT("%*ls"), width, (const wchar_t *)string);
			else
				PRINT(output, TEXT("%*s"), width, (const char *)string);
			va_end(part_arguments);
			va_copy(part_arguments, arguments);
			part = spec.conversion + 1;
		}
		s = spec.conversion;
	}
	if (output) {
		NAME(write_part)(output, part, s, part_arguments);
		fclose(output);
		output = NULL;
		result = text ? NAME(escape)(text) : NULL;
	}
done:
	if (output)
		fclose(output);
	free(text);
	va_end(part_arguments);
	va_end(arguments);
	return result;
}

#undef CHAR
#undef NAME
#undef TEXT
#undef OPEN
#undef PRINT
#undef VPRINT
