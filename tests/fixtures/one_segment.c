#define VALUES 65536

extern const int one_segment_data[VALUES];
const int one_segment_data[VALUES] = { [0] = 1, [VALUES / 2] = 2, [VALUES - 1] = 3 };

int one_segment_sum(void)
{
	int sum = 0;
	for (int i = 0; i < VALUES; i++)
		sum += one_segment_data[i];
	return sum;
}
