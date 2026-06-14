#pragma once

#define ZEN_DEBUG_BREAK (__nop(), __debugbreak())
#define ZEN_FORCEINLINE __forceinline
#define ZEN_NOINLINE __declspec(noinline)

#define ZEN_DLLEXPORT __declspec(dllexport)
#define ZEN_DLLIMPORT __declspec(dllimport)

// 無名構造体
#pragma warning(disable: 4201)
