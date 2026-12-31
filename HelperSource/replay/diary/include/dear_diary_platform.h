// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 githmagl - Dear Diary, https://github.com/githmagl/dear-diary (additional terms: NOTICE.md)
// Dear Diary - platform seam between the two runtime builds (the unit-test builds use neither):
//   * DearDiary.asi    Windows / Proton / LarpCity: clang-cl, Win64 ABI, SEH.
//   * libdear_diary.so PengVIn native mod (ABI v1.6): GCC / Clang on Linux, DEARDIARY_PENGVIN defined, the Win32
//                      names come from pengvin/compat and the title is reached through pengvin/include/ddp.h.
//
//   DD_RUNTIME      1 in both runtime builds.
//   DD_GAMEABI      calling convention of the title's functions and of every function of ours the title calls. Win64
//                   is the default convention of the .asi (empty); the .so has to ask for it.
//   DD_TRY {..} DD_EXCEPT {..}
//                   a block that may fault on title memory or inside title code. SEH on Windows, PengVIn's
//                   memory_ext.run_guarded in the .so. No `return` / `break` / `goto` out of the first block (there it
//                   is the body of a lambda) and nothing with a destructor alive across a fault.
#pragma once

#if defined(DEARDIARY_PENGVIN)

#include "ddp.h"
#define DD_RUNTIME 1
#define DD_GAMEABI __attribute__((ms_abi))
#define DD_TRY if (!::ddp::guarded([&]()
#define DD_EXCEPT ))

#else

#if defined(_WIN32) && defined(_MSC_VER)
#define DD_RUNTIME 1
#endif
#define DD_GAMEABI
#define DD_TRY __try
#define DD_EXCEPT __except (EXCEPTION_EXECUTE_HANDLER)

#endif
