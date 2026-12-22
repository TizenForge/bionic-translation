#define JOIN2(a, b) a##b
#define JOIN(a, b) JOIN2(a, b)

int scope_value(void)
{
	return SCOPE;
}

int JOIN(scope_call_, SCOPE)(void)
{
	return scope_value();
}
