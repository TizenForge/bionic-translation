// Enough relocations of each kind to fill more than one group and more than one batch of the linker.
extern int fixture_weak(void);
extern int *fixture_tls_address(void);

#define R4(m, n) m(n), m(n + 1), m(n + 2), m(n + 3)
#define R16(m, n) R4(m, n), R4(m, n + 4), R4(m, n + 8), R4(m, n + 12)
#define R64(m, n) R16(m, n), R16(m, n + 16), R16(m, n + 32), R16(m, n + 48)
#define R256(m, n) R64(m, n), R64(m, n + 64), R64(m, n + 128), R64(m, n + 192)

static int values[256];
#define POINTER(n) &values[n]
#define SPARSE(n) { &values[255 - (n)], n }
#define SYMBOL(n) { (void *)fixture_weak, (void *)fixture_tls_address, n }

static int *volatile dense[] = { R256(POINTER, 0) };
static const struct { int *volatile pointer; long number; } sparse[] = { R256(SPARSE, 0) };
static const struct { void *volatile weak; void *volatile tls; long number; } symbols[] = { R256(SYMBOL, 0) };

// returns the number of the wrong entries
int packed_errors(void *weak, void *tls)
{
	int errors = 0;
	for (int i = 0; i < 256; i++) {
		errors += dense[i] != &values[i];
		errors += sparse[i].pointer != &values[255 - i] || sparse[i].number != i;
		errors += symbols[i].weak != weak || symbols[i].tls != tls || symbols[i].number != i;
	}
	return errors;
}
