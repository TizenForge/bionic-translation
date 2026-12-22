int scope_call_1(void);
int scope_call_2(void);

int scope_result(void)
{
	return 10 * scope_call_1() + scope_call_2();
}
