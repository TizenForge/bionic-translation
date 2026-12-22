int cycle_b_call(void);
int cycle_b_constructed(void);
int cycle_a_value = 1;
static int constructed_after_b;

__attribute__((constructor)) static void construct(void)
{
	constructed_after_b = cycle_b_constructed();
}

int cycle_a_call(void)
{
	return cycle_a_value + 1;
}

int cycle_a_result(void)
{
	return cycle_b_call() + constructed_after_b;
}
