extern int cycle_a_value;
int cycle_a_call(void);
static int constructed;

__attribute__((constructor)) static void construct(void)
{
	constructed = 100;
}

int cycle_b_constructed(void)
{
	return constructed;
}

int cycle_b_call(void)
{
	return 10 * cycle_a_value + cycle_a_call();
}
