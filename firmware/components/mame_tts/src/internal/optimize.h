// SPDX-License-Identifier: Apache-2.0
// First in every source file: Arduino compiles for size, which costs speed here.
#pragma once
#if defined(ARDUINO) && defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("O2", "no-math-errno")
#endif
