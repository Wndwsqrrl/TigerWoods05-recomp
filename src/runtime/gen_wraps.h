/* Force-included (CMakeLists.txt) into the generated files that define the
 * functions src/runtime/title_glue.cpp replaces.
 *
 * The function-like macro renames only what is followed by "(void)" -- the
 * definition and its declaration -- to sub_X_gen. Calls pass the bare name
 * (RECOMP_ABI_CALL(va, sub_X) expands to (sub_X)(), where the name is not
 * followed by '('), so every caller in every file and the dispatch table
 * reach the wrapper of the same name. A re-lift that moves a function to
 * another file fails the link loudly. */
#ifndef TW05_GEN_WRAPS_H
#define TW05_GEN_WRAPS_H

/* sub_00094800 (recomp_0009.c): render routine reading the context at
 * [0x29A4E4]; the wrapper returns at once while it is null (demo teardown). */
#define sub_00094800(x) TW05_WRAP_00094800_##x
#define TW05_WRAP_00094800_void sub_00094800_gen(void)
#define TW05_WRAP_00094800_ (sub_00094800)()
void (sub_00094800)(void);

/* sub_00265801 (recomp_0049.c): XAPI XInputGetCapabilities, answered without
 * a USB round trip. */
#define sub_00265801(x) TW05_WRAP_00265801_##x
#define TW05_WRAP_00265801_void sub_00265801_gen(void)
#define TW05_WRAP_00265801_ (sub_00265801)()
void (sub_00265801)(void);

#endif
