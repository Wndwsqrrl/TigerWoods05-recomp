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

/* sub_0005FEA0, sub_0005FF00, sub_00060360 (recomp_0006.c): the three readers
 * of the Real Time Event dates, which stop at 2007. */
#define sub_0005FEA0(x) TW05_WRAP_0005FEA0_##x
#define TW05_WRAP_0005FEA0_void sub_0005FEA0_gen(void)
#define TW05_WRAP_0005FEA0_ (sub_0005FEA0)()
void (sub_0005FEA0)(void);

#define sub_0005FF00(x) TW05_WRAP_0005FF00_##x
#define TW05_WRAP_0005FF00_void sub_0005FF00_gen(void)
#define TW05_WRAP_0005FF00_ (sub_0005FF00)()
void (sub_0005FF00)(void);

#define sub_00060360(x) TW05_WRAP_00060360_##x
#define TW05_WRAP_00060360_void sub_00060360_gen(void)
#define TW05_WRAP_00060360_ (sub_00060360)()
void (sub_00060360)(void);

/* sub_00094800 (recomp_0009.c): terrain bucket render callback using the
 * context at [0x29A4E4]; returns at once while that is null, and marks its
 * memcpy calls for the range guard below. */
#define sub_00094800(x) TW05_WRAP_00094800_##x
#define TW05_WRAP_00094800_void sub_00094800_gen(void)
#define TW05_WRAP_00094800_ (sub_00094800)()
void (sub_00094800)(void);

/* sub_00179BE0 (recomp_0030.c): spins until the GPU's frame-done callback
 * sets a flag; sleeps until it does instead. */
#define sub_00179BE0(x) TW05_WRAP_00179BE0_##x
#define TW05_WRAP_00179BE0_void sub_00179BE0_gen(void)
#define TW05_WRAP_00179BE0_ (sub_00179BE0)()
void (sub_00179BE0)(void);

/* sub_00200CD0 (recomp_0041.c): D3D's KickOff, without the spin on the
 * flush bit. */
#define sub_00200CD0(x) TW05_WRAP_00200CD0_##x
#define TW05_WRAP_00200CD0_void sub_00200CD0_gen(void)
#define TW05_WRAP_00200CD0_ (sub_00200CD0)()
void (sub_00200CD0)(void);

/* sub_00200EB0 (recomp_0041.c): D3D's BlockOnTime, without the spin on the
 * completion fence. */
#define sub_00200EB0(x) TW05_WRAP_00200EB0_##x
#define TW05_WRAP_00200EB0_void sub_00200EB0_gen(void)
#define TW05_WRAP_00200EB0_ (sub_00200EB0)()
void (sub_00200EB0)(void);

/* sub_001FC4A0 (recomp_0041.c): D3D's GetVisibilityTestResult; a test still
 * counting gives its slot's previous count. */
#define sub_001FC4A0(x) TW05_WRAP_001FC4A0_##x
#define TW05_WRAP_001FC4A0_void sub_001FC4A0_gen(void)
#define TW05_WRAP_001FC4A0_ (sub_001FC4A0)()
void (sub_001FC4A0)(void);

/* sub_00265801 (recomp_0049.c): XAPI XInputGetCapabilities, answered without
 * a USB round trip. */
#define sub_00265801(x) TW05_WRAP_00265801_##x
#define TW05_WRAP_00265801_void sub_00265801_gen(void)
#define TW05_WRAP_00265801_ (sub_00265801)()
void (sub_00265801)(void);

/* sub_0008DD60 (recomp_0008.c): destroy a view slot; a slot that is still
 * the current view leaves the view on a copy of it first. */
#define sub_0008DD60(x) TW05_WRAP_0008DD60_##x
#define TW05_WRAP_0008DD60_void sub_0008DD60_gen(void)
#define TW05_WRAP_0008DD60_ (sub_0008DD60)()
void (sub_0008DD60)(void);

/* sub_0008E170 (recomp_0008.c): a view's frustum; its side planes are
 * widened to the window's shape afterwards. */
#define sub_0008E170(x) TW05_WRAP_0008E170_##x
#define TW05_WRAP_0008E170_void sub_0008E170_gen(void)
#define TW05_WRAP_0008E170_ (sub_0008E170)()
void (sub_0008E170)(void);

/* recomp_0044.c: XOnline thunks answered by src/runtime/xonline_signin.cpp
 * (Startup, GetUsers, Logon, LogonTaskGetResults, GetLogonUsers,
 * TaskContinue, TaskClose). */
#define sub_00232F98(x) TW05_WRAP_00232F98_##x
#define TW05_WRAP_00232F98_void sub_00232F98_gen(void)
#define TW05_WRAP_00232F98_ (sub_00232F98)()
void (sub_00232F98)(void);
#define sub_00232AB6(x) TW05_WRAP_00232AB6_##x
#define TW05_WRAP_00232AB6_void sub_00232AB6_gen(void)
#define TW05_WRAP_00232AB6_ (sub_00232AB6)()
void (sub_00232AB6)(void);
#define sub_00232AC1(x) TW05_WRAP_00232AC1_##x
#define TW05_WRAP_00232AC1_void sub_00232AC1_gen(void)
#define TW05_WRAP_00232AC1_ (sub_00232AC1)()
void (sub_00232AC1)(void);
#define sub_00232AD0(x) TW05_WRAP_00232AD0_##x
#define TW05_WRAP_00232AD0_void sub_00232AD0_gen(void)
#define TW05_WRAP_00232AD0_ (sub_00232AD0)()
void (sub_00232AD0)(void);
#define sub_00232ADB(x) TW05_WRAP_00232ADB_##x
#define TW05_WRAP_00232ADB_void sub_00232ADB_gen(void)
#define TW05_WRAP_00232ADB_ (sub_00232ADB)()
void (sub_00232ADB)(void);
#define sub_00232AA0(x) TW05_WRAP_00232AA0_##x
#define TW05_WRAP_00232AA0_void sub_00232AA0_gen(void)
#define TW05_WRAP_00232AA0_ (sub_00232AA0)()
void (sub_00232AA0)(void);
#define sub_00232AAB(x) TW05_WRAP_00232AAB_##x
#define TW05_WRAP_00232AAB_void sub_00232AAB_gen(void)
#define TW05_WRAP_00232AAB_ (sub_00232AAB)()
void (sub_00232AAB)(void);
#define sub_00232AE6(x) TW05_WRAP_00232AE6_##x
#define TW05_WRAP_00232AE6_void sub_00232AE6_gen(void)
#define TW05_WRAP_00232AE6_ (sub_00232AE6)()
void (sub_00232AE6)(void);
#define sub_00232B2B(x) TW05_WRAP_00232B2B_##x
#define TW05_WRAP_00232B2B_void sub_00232B2B_gen(void)
#define TW05_WRAP_00232B2B_ (sub_00232B2B)()
void (sub_00232B2B)(void);
/* recomp_0039.c / recomp_0047.c: XNetGetEthernetLinkStatus and the
 * XNetGetTitleXnAddr thunk, answered by xonline_signin.cpp. */
#define sub_001EDE09(x) TW05_WRAP_001EDE09_##x
#define TW05_WRAP_001EDE09_void sub_001EDE09_gen(void)
#define TW05_WRAP_001EDE09_ (sub_001EDE09)()
void (sub_001EDE09)(void);
#define sub_0025342A(x) TW05_WRAP_0025342A_##x
#define TW05_WRAP_0025342A_void sub_0025342A_gen(void)
#define TW05_WRAP_0025342A_ (sub_0025342A)()
void (sub_0025342A)(void);
#define sub_0025358F(x) TW05_WRAP_0025358F_##x
#define TW05_WRAP_0025358F_void sub_0025358F_gen(void)
#define TW05_WRAP_0025358F_ (sub_0025358F)()
void (sub_0025358F)(void);
#define sub_002533A5(x) TW05_WRAP_002533A5_##x
#define TW05_WRAP_002533A5_void sub_002533A5_gen(void)
#define TW05_WRAP_002533A5_ (sub_002533A5)()
void (sub_002533A5)(void);
#define sub_002533B0(x) TW05_WRAP_002533B0_##x
#define TW05_WRAP_002533B0_void sub_002533B0_gen(void)
#define TW05_WRAP_002533B0_ (sub_002533B0)()
void (sub_002533B0)(void);
#define sub_002533F4(x) TW05_WRAP_002533F4_##x
#define TW05_WRAP_002533F4_void sub_002533F4_gen(void)
#define TW05_WRAP_002533F4_ (sub_002533F4)()
void (sub_002533F4)(void);
#define sub_0025359A(x) TW05_WRAP_0025359A_##x
#define TW05_WRAP_0025359A_void sub_0025359A_gen(void)
#define TW05_WRAP_0025359A_ (sub_0025359A)()
void (sub_0025359A)(void);

/* Winsock thunks (recomp_0047.c): stream sockets are virtual under TW05_EA_CAPTURE=1 (xonline_signin.cpp). */
#define sub_00253435(x) TW05_WRAP_00253435_##x
#define TW05_WRAP_00253435_void sub_00253435_gen(void)
#define TW05_WRAP_00253435_ (sub_00253435)()
void (sub_00253435)(void);
#define sub_00253440(x) TW05_WRAP_00253440_##x
#define TW05_WRAP_00253440_void sub_00253440_gen(void)
#define TW05_WRAP_00253440_ (sub_00253440)()
void (sub_00253440)(void);
#define sub_0025344B(x) TW05_WRAP_0025344B_##x
#define TW05_WRAP_0025344B_void sub_0025344B_gen(void)
#define TW05_WRAP_0025344B_ (sub_0025344B)()
void (sub_0025344B)(void);
#define sub_00253456(x) TW05_WRAP_00253456_##x
#define TW05_WRAP_00253456_void sub_00253456_gen(void)
#define TW05_WRAP_00253456_ (sub_00253456)()
void (sub_00253456)(void);
#define sub_00253470(x) TW05_WRAP_00253470_##x
#define TW05_WRAP_00253470_void sub_00253470_gen(void)
#define TW05_WRAP_00253470_ (sub_00253470)()
void (sub_00253470)(void);
#define sub_00253486(x) TW05_WRAP_00253486_##x
#define TW05_WRAP_00253486_void sub_00253486_gen(void)
#define TW05_WRAP_00253486_ (sub_00253486)()
void (sub_00253486)(void);
#define sub_00253491(x) TW05_WRAP_00253491_##x
#define TW05_WRAP_00253491_void sub_00253491_gen(void)
#define TW05_WRAP_00253491_ (sub_00253491)()
void (sub_00253491)(void);
#define sub_002534B2(x) TW05_WRAP_002534B2_##x
#define TW05_WRAP_002534B2_void sub_002534B2_gen(void)
#define TW05_WRAP_002534B2_ (sub_002534B2)()
void (sub_002534B2)(void);
#define sub_002534DB(x) TW05_WRAP_002534DB_##x
#define TW05_WRAP_002534DB_void sub_002534DB_gen(void)
#define TW05_WRAP_002534DB_ (sub_002534DB)()
void (sub_002534DB)(void);
#define sub_00253504(x) TW05_WRAP_00253504_##x
#define TW05_WRAP_00253504_void sub_00253504_gen(void)
#define TW05_WRAP_00253504_ (sub_00253504)()
void (sub_00253504)(void);
#define sub_0025347B(x) TW05_WRAP_0025347B_##x
#define TW05_WRAP_0025347B_void sub_0025347B_gen(void)
#define TW05_WRAP_0025347B_ (sub_0025347B)()
void (sub_0025347B)(void);
#define sub_00251063(x) TW05_WRAP_00251063_##x
#define TW05_WRAP_00251063_void sub_00251063_gen(void)
#define TW05_WRAP_00251063_ (sub_00251063)()
void (sub_00251063)(void);
#define sub_00232B63(x) TW05_WRAP_00232B63_##x
#define TW05_WRAP_00232B63_void sub_00232B63_gen(void)
#define TW05_WRAP_00232B63_ (sub_00232B63)()
void (sub_00232B63)(void);
#define sub_00232B6E(x) TW05_WRAP_00232B6E_##x
#define TW05_WRAP_00232B6E_void sub_00232B6E_gen(void)
#define TW05_WRAP_00232B6E_ (sub_00232B6E)()
void (sub_00232B6E)(void);
#define sub_00253461(x) TW05_WRAP_00253461_##x
#define TW05_WRAP_00253461_void sub_00253461_gen(void)
#define TW05_WRAP_00253461_ (sub_00253461)()
void (sub_00253461)(void);
#define sub_002534F5(x) TW05_WRAP_002534F5_##x
#define TW05_WRAP_002534F5_void sub_002534F5_gen(void)
#define TW05_WRAP_002534F5_ (sub_002534F5)()
void (sub_002534F5)(void);
#define sub_0025351E(x) TW05_WRAP_0025351E_##x
#define TW05_WRAP_0025351E_void sub_0025351E_gen(void)
#define TW05_WRAP_0025351E_ (sub_0025351E)()
void (sub_0025351E)(void);
#define sub_00232B36(x) TW05_WRAP_00232B36_##x
#define TW05_WRAP_00232B36_void sub_00232B36_gen(void)
#define TW05_WRAP_00232B36_ (sub_00232B36)()
void (sub_00232B36)(void);
#define sub_002533BB(x) TW05_WRAP_002533BB_##x
#define TW05_WRAP_002533BB_void sub_002533BB_gen(void)
#define TW05_WRAP_002533BB_ (sub_002533BB)()
void (sub_002533BB)(void);
/* The title's compiled-out debug printf (TW05_TITLE_LOG) */
#define sub_000EB560(x) TW05_WRAP_000EB560_##x
#define TW05_WRAP_000EB560_void sub_000EB560_gen(void)
#define TW05_WRAP_000EB560_ (sub_000EB560)()
void (sub_000EB560)(void);
/* The front end's way into the title, and the movie player (pc_menu.cpp) */
#define sub_00111E90(x) TW05_WRAP_00111E90_##x
#define TW05_WRAP_00111E90_void sub_00111E90_gen(void)
#define TW05_WRAP_00111E90_ (sub_00111E90)()
void (sub_00111E90)(void);
#define sub_00175890(x) TW05_WRAP_00175890_##x
#define TW05_WRAP_00175890_void sub_00175890_gen(void)
#define TW05_WRAP_00175890_ (sub_00175890)()
void (sub_00175890)(void);
/* The title's other XOnline / XNet entry points: traced, not answered. */
#include "live_trace_wraps.h"

#endif
