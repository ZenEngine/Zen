#pragma once

#define ZEN_IMPLEMENT_FLAG_OPERATORS(T)                                                                                   \
inline constexpr T operator^(T a, T b)                                                                                    \
{                                                                                                                         \
	return static_cast<T>(static_cast<__underlying_type(T)>(a) ^ static_cast<__underlying_type(T)>(b));                   \
}                                                                                                                         \
inline constexpr T operator&(T a, T b)                                                                                    \
{                                                                                                                         \
    return static_cast<T>(static_cast<__underlying_type(T)>(a) & static_cast<__underlying_type(T)>(b)); \
}                                                                                                                         \
inline constexpr T operator|(T a, T b)                                                                                    \
{                                                                                                                         \
    return static_cast<T>(static_cast<__underlying_type(T)>(a) | static_cast<__underlying_type(T)>(b));                   \
}                                                                                                                         \
inline constexpr T& operator&=(T& a, T b)                                                                                 \
{                                                                                                                         \
    return a = (a & b);                                                                                                   \
}                                                                                                                         \
inline constexpr T& operator|=(T& a, T b)                                                                                 \
{                                                                                                                         \
    return a = (a | b);                                                                                                   \
}                                                                                                                         \
inline constexpr T& operator^=(T& a, T b)                                                                                 \
{                                                                                                                         \
    return a = (a ^ b);                                                                                                   \
}                                                                                                                         \
inline constexpr bool operator!(T a)                                                                                      \
{                                                                                                                         \
    return !static_cast<__underlying_type(T)>(a);                                                                         \
}                                                                                                                         \
inline constexpr T operator~(T a)                                                                                         \
{                                                                                                                         \
    return static_cast<T>(~static_cast<__underlying_type(T)>(a));                                                \
}

namespace zen
{
    template<typename T>
    constexpr bool EnumContainsFlags(T target, T other)
    {
        return (static_cast<__underlying_type(T)>(target) & static_cast<__underlying_type(T)>(other)) == static_cast<__underlying_type(T)>(other);
    }

    template<typename T>
    constexpr void EnumAddFlags(T& target, T flagsToAdd)
    {
        target |= flagsToAdd;
    }

    template<typename T>
    constexpr void EnumRemoveFlags(T& target, T flagsToRemove)
    {
        target &= ~flagsToRemove;
    }

    template<typename T>
    constexpr void EnumSetFlags(T& target, T flagsToSet, bool value)
    {
        if (value)
        {
            zen::EnumAddFlags(target, flagsToSet);
        }
        else
        {
            zen::EnumRemoveFlags(target, flagsToSet);
        }
    }
}
