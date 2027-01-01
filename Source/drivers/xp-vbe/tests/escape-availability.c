/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <windows.h>

/* A read-only check of the release interface, not a state-modification
 * request or a stress test. No lab payloads are sent. */
int main(void)
{
    HDC dc = GetDC(NULL);
    ULONG code, stats[128];
    unsigned failures = 0;
    int result;
    if (!dc) return 2;
    for (code = 0x56414702UL; code <= 0x56414710UL; ++code) {
        BOOL expected = code == 0x56414703UL;
        ZeroMemory(stats, sizeof(stats));
        result = ExtEscape(dc, code, 0, NULL, sizeof(stats), (LPSTR)stats);
        if ((result > 0) != expected) {
            printf("FAIL: escape %08lx returned %d\n", code, result);
            ++failures;
        }
        if (expected && result > 0)
            printf("PASS: aggregate stats (native revision %lx)\n", stats[14]);
    }
    /* Do not include custom-mode operation codes 0x11/0x12 in this test. */
    ZeroMemory(stats, sizeof(stats));
    result = ExtEscape(dc, 0x5641471EUL, 0, NULL, 3*sizeof(ULONG), (LPSTR)stats);
    if (result > 0) {
        puts("FAIL: lifecycle diagnostic exported by release driver");
        ++failures;
    }
    ReleaseDC(NULL, dc);
    if (!failures) puts("PASS: lab-only escapes absent");
    return failures ? 1 : 0;
}
