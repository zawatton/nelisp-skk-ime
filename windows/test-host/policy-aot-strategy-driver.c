/* Private ABI/semantics probe; all decisions come from NeLisp's COFF object. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <stdio.h>

extern long long policy_probe(long long kind, long long a, long long b, long long c);

int main(void) {
    long long kind, a, b, c;
    unsigned long count = 0;
    while (scanf("%lld %lld %lld %lld", &kind, &a, &b, &c) == 4) {
        printf("%lld\n", policy_probe(kind, a, b, c));
        ++count;
    }
    PROCESS_MEMORY_COUNTERS_EX memory = {0};
    memory.cb = sizeof(memory);
    if (!GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)&memory,
                              sizeof(memory))) return 2;
    fprintf(stderr, "{\"cases\":%lu,\"resident\":%llu,\"private_commit\":%llu}\n",
            count, (unsigned long long)memory.WorkingSetSize,
            (unsigned long long)memory.PrivateUsage);
    return 0;
}
