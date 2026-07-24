#pragma once

// Windows.hを安全な設定でincludeするためのラッパー。
// min/maxマクロ汚染を防ぐため、Windows APIが必要なファイルはWindows.hではなくこちらをincludeすること。
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <Windows.h> // IWYU pragma: export
