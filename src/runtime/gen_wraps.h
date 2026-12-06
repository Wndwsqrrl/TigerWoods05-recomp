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

/* sub_00094800 (recomp_0009.c): terrain bucket render callback using the
 * context at [0x29A4E4]; returns at once while that is null, and marks its
 * memcpy calls for the range guard below. */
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

/* sub_00179E30 (recomp_0030.c): the title's memcpy; inside sub_00094800 a
 * copy outside guest RAM (freed scene data after a scene switch) is dropped. */
#define sub_00179E30(x) TW05_WRAP_00179E30_##x
#define TW05_WRAP_00179E30_void sub_00179E30_gen(void)
#define TW05_WRAP_00179E30_ (sub_00179E30)()
void (sub_00179E30)(void);

/* sub_0008DD60 (recomp_0008.c): destroy a view slot; a slot that is still
 * the current view leaves the view on a copy of it first. */
#define sub_0008DD60(x) TW05_WRAP_0008DD60_##x
#define TW05_WRAP_0008DD60_void sub_0008DD60_gen(void)
#define TW05_WRAP_0008DD60_ (sub_0008DD60)()
void (sub_0008DD60)(void);

#endif
