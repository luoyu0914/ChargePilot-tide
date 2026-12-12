#include <stdint.h>
#include <stdlib.h>

#ifdef CP_STATIC_GLIBC
/* Minimal stubs for pure-C static linking without C++ unwind tables */
void _Unwind_Resume(void *exc) {
    (void)exc;
    abort();
}
uintptr_t _Unwind_GetCFA(void *ctx) {
    (void)ctx;
    return 0;
}
int _Unwind_ForcedUnwind(void *exc, void *stop, void *stop_arg) {
    (void)exc;
    (void)stop;
    (void)stop_arg;
    abort();
}
int __gcc_personality_v0(void) {
    abort();
}
__attribute__((weak)) int __system_property_get(const char *name, char *value) {
    (void)name;
    if (value) value[0] = '\0';
    return 0;
}
#endif
