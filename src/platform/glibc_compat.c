// Linux with glibc only: the float maths functions bound to their first
// version. glibc 2.43 added new versions of asinf, acosf, atan2f, log10f and
// sqrtf, and a program built against it would not start on an older glibc
// (Ubuntu 24.04 has 2.38). The linker sends each call here (--wrap, see
// CMakeLists.txt); the results are the same.

#define TW05_OLD(name, ver)                                              \
    float tw05_##name##_old(float);                                      \
    __asm__(".symver tw05_" #name "_old, " #name "@" ver);

#define TW05_OLD2(name, ver)                                             \
    float tw05_##name##_old(float, float);                               \
    __asm__(".symver tw05_" #name "_old, " #name "@" ver);

TW05_OLD(asinf, "GLIBC_2.2.5")
TW05_OLD(acosf, "GLIBC_2.2.5")
TW05_OLD(log10f, "GLIBC_2.2.5")
TW05_OLD(sqrtf, "GLIBC_2.2.5")
TW05_OLD2(atan2f, "GLIBC_2.2.5")

float __wrap_asinf(float x) { return tw05_asinf_old(x); }
float __wrap_acosf(float x) { return tw05_acosf_old(x); }
float __wrap_log10f(float x) { return tw05_log10f_old(x); }
float __wrap_sqrtf(float x) { return tw05_sqrtf_old(x); }
float __wrap_atan2f(float y, float x) { return tw05_atan2f_old(y, x); }
