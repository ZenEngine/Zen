#pragma once

#define ZEN_DEBUG_BREAK (__nop(), __debugbreak())
#define ZEN_FORCEINLINE __forceinline

#define ZEN_DLLEXPORT __declspec(dllexport)
#define ZEN_DLLIMPORT __declspec(dllimport)

#pragma warning(disable: 4201)