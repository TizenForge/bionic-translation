extern _Thread_local int fixture_tls;
static _Thread_local int own_tls = 1;
int fixture_weak(void);

int *user_tls_address(void)
{
	own_tls++;
	return &fixture_tls;
}

int user_call(void)
{
	return fixture_weak();
}
