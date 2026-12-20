/* See LICENSE for license details.
 *
 * test-asm — fuzz-compares the hand-written x86_64 assembly helpers
 * against portable C reference implementations.  Built only on x86_64
 * Linux with the asm module enabled (see run-tests.sh).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* the assembly module (no kwm.h here: keeps this test X11-free) */
int kwm_streq(const char *a, const char *b);
int kwm_win_find(const unsigned long *wins, int n, unsigned long w);

static int
c_streq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static int
c_win_find(const unsigned long *wins, int n, unsigned long w)
{
	int i;
	for (i = 0; i < n; i++)
		if (wins[i] == w)
			return i;
	return -1;
}

int
main(void)
{
	long iter;
	int fails = 0;
	static const char alpha[] = { 'a', 'b', 'c', 'x', 'y', 'z' };

	srand((unsigned)time(NULL));

	/* --- kwm_streq fuzz --- */
	for (iter = 0; iter < 200000; iter++) {
		char a[16], b[16];
		int la, lb, i;

		la = rand() % 13;
		for (i = 0; i < la; i++)
			a[i] = alpha[rand() % 6];
		a[la] = '\0';

		if (rand() % 2) {
			/* half the time: b is a near-miss or exact copy of a */
			lb = la;
			memcpy(b, a, (size_t)la + 1);
			if (lb && (rand() % 2))
				b[rand() % lb] = alpha[rand() % 6]; /* break it */
			if (rand() % 4 == 0 && lb < 15) {
				b[lb] = alpha[rand() % 6]; /* extend it */
				b[lb + 1] = '\0';
			}
		} else {
			lb = rand() % 13;
			for (i = 0; i < lb; i++)
				b[i] = alpha[rand() % 6];
			b[lb] = '\0';
		}
		if (kwm_streq(a, b) != c_streq(a, b)) {
			if (fails < 5)
				fprintf(stderr, "streq mismatch: '%s' vs '%s'\n", a, b);
			fails++;
		}
	}

	/* --- kwm_win_find fuzz --- */
	for (iter = 0; iter < 100000; iter++) {
		unsigned long wins[32];
		unsigned long w;
		int n, i;

		n = rand() % 33;
		for (i = 0; i < n; i++)
			wins[i] = (unsigned long)rand() * 65536UL + (unsigned long)rand();
		if (n && (rand() % 2))
			w = wins[rand() % n];           /* planted hit */
		else
			w = (unsigned long)rand() * 65536UL + (unsigned long)rand();
		if (kwm_win_find(wins, n, w) != c_win_find(wins, n, w)) {
			if (fails < 5)
				fprintf(stderr, "win_find mismatch: n=%d w=%lu\n", n, w);
			fails++;
		}
	}

	if (fails) {
		printf("ASM TEST FAIL (%d mismatches)\n", fails);
		return 1;
	}
	printf("ASM TEST OK (300k cases)\n");
	return 0;
}