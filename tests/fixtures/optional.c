__attribute__((weak)) int *missing_call(void);
int fixture_weak(void);

int optional_is_present(void)
{
	return missing_call != 0;
}

int optional_call(void)
{
	return fixture_weak();
}
