void fixture_missing_function(void);
int *fixture_tls_address(void);

int *missing_call(void)
{
	fixture_missing_function();
	return fixture_tls_address();
}
