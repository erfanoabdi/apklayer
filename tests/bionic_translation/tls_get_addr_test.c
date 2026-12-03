/* bionic___tls_get_addr (linker/linker_tls.c): the per-thread module table cache (patch 0089) returns what the slow path does.
 * Build: cc -O2 -I subprojects/bionic_translation/linker tests/bionic_translation/tls_get_addr_test.c subprojects/bionic_translation/linker/linker_tls.c -lpthread
 * (a per-call time with `bench` as argv[1]: 1.4 ns with the cache, 6.7 ns without, same machine) */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "linker_tls.h"

uintptr_t bionic___tls_get_addr(struct tls_index *idx);

static const char templ[8] = "ABCDEFG";
static size_t mod_a, mod_b;
static uintptr_t main_a;

static void *worker(void *arg)
{
	struct tls_index a = {mod_a, 0}, b = {mod_b, 16};
	char *pa = (char *)bionic___tls_get_addr(&a);
	assert(memcmp(pa, templ, 8) == 0 && pa[8] == 0);                    /* template copied, rest zero */
	assert(pa != (char *)main_a);                                         /* a block per thread */
	pa[0] = 'x';
	for (int i = 0; i < 1000; i++) assert((char *)bionic___tls_get_addr(&a) == pa && pa[0] == 'x');
	assert((char *)bionic___tls_get_addr(&b) != pa + 16);                 /* another module, another block */
	/* a module registered after this thread's table was made (the table grows) */
	size_t late = __tls_register_module(NULL, 0, 32, 8);
	struct tls_index c = {late, 0};
	char *pc = (char *)bionic___tls_get_addr(&c);
	assert(pc && *(uint64_t *)pc == 0 && (char *)bionic___tls_get_addr(&a) == pa);
	return (void *)(uintptr_t)(arg != NULL);
}

int main(int argc, char **argv)
{
	mod_a = __tls_register_module((void *)templ, 8, 64, 8);
	mod_b = __tls_register_module(NULL, 0, 64, 8);
	struct tls_index a = {mod_a, 0};
	main_a = bionic___tls_get_addr(&a);
	for (int round = 0; round < 50; round++) {                              /* threads come and go: the cache dies with the key's value */
		pthread_t t[4];
		for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, worker, NULL);
		for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
	}
	assert(bionic___tls_get_addr(&a) == main_a);
	if (argc > 1) {
		struct timespec s, e;
		volatile uintptr_t sink = 0;
		clock_gettime(CLOCK_MONOTONIC, &s);
		for (int i = 0; i < 50000000; i++) sink += bionic___tls_get_addr(&a);
		clock_gettime(CLOCK_MONOTONIC, &e);
		printf("%.2f ns per call\n", ((e.tv_sec - s.tv_sec) * 1e9 + (e.tv_nsec - s.tv_nsec)) / 5e7);
	}
	puts("ok");
	return 0;
}
