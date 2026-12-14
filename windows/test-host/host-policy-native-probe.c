/* Test-only numeric ABI driver; no decision implementation. */
#include <stdio.h>
#include <stdint.h>
extern int64_t policy_native_probe(int64_t, int64_t, int64_t, int64_t);
int main(void) {
    long long kind, a, b, c;
    while (scanf("%lld %lld %lld %lld", &kind, &a, &b, &c) == 4)
        printf("%lld\n", (long long)policy_native_probe(kind, a, b, c));
    return ferror(stdin) || ferror(stdout);
}
