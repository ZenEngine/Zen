#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/CoreTypes.h>
#include <ZnCore/AssertionMacros.h>

namespace zen
{
    struct Vector2i final
    {
        /**
        * @brief デフォルトコンストラクタ
        */
        constexpr Vector2i() noexcept;

        /**
        * @brief すべての成分をひとつの値で初期化するコンストラクタ。
        *
        * @param[in] inValue すべての値をinValueで初期化
        */
        explicit constexpr Vector2i(int32_t value) noexcept;

        /**
        * @brief 各成分をそれぞれの値で初期化するコンストラクタ。
        *
        * @param[in] x X成分
        * @param[in] y Y成分
        */
        constexpr Vector2i(int32_t x, int32_t y) noexcept;

        /**
        * @brief コピーコンストラクタ
        */
        Vector2i(const Vector2i& other) noexcept = default;

        /**
        * @brief コピー代入演算子
        */
        Vector2i& operator=(const Vector2i& other) noexcept = default;

        /**
        * @brief ムーブコンストラクタ
        */
        Vector2i(Vector2i&& other) noexcept = default;

        /**
        * @brief ムーブ代入演算子
        */
        Vector2i& operator=(Vector2i&& other) noexcept = default;

        /**
        * @brief デストラクタ
        */
        ~Vector2i() noexcept = default;

        [[nodiscard]] Vector2i operator-() const noexcept;
        [[nodiscard]] Vector2i operator+(const Vector2i& v) const noexcept;
        [[nodiscard]] Vector2i operator-(const Vector2i& v) const noexcept;
        [[nodiscard]] Vector2i operator*(const Vector2i& v) const noexcept;
        [[nodiscard]] Vector2i operator*(int32_t scale) const noexcept;
        [[nodiscard]] Vector2i operator/(const Vector2i& v) const noexcept;

        [[nodiscard]] bool operator==(const Vector2i& v) const noexcept;
        [[nodiscard]] bool operator!=(const Vector2i& v) const noexcept;
        int32_t& operator[](int32_t index) noexcept;
        int32_t operator[](int32_t index) const noexcept;

        Vector2i& operator+=(const Vector2i& v) noexcept;
        Vector2i& operator-=(const Vector2i& v) noexcept;
        Vector2i& operator*=(const Vector2i& v) noexcept;
        Vector2i& operator/=(const Vector2i& v) noexcept;

        friend Vector2i operator*(int32_t scale, const Vector2i& v) noexcept;

        [[nodiscard]]
        constexpr int32_t GetX() const noexcept;

        [[nodiscard]]
        constexpr int32_t GetY() const noexcept;

        constexpr void SetX(int32_t x) noexcept;
        constexpr void SetY(int32_t y) noexcept;

        ZNCORE_API static const Vector2i Zero;
        ZNCORE_API static const Vector2i One;

    private:
        int32_t _x;
        int32_t _y;
    };

    ZEN_FORCEINLINE constexpr Vector2i::Vector2i() noexcept
        : Vector2i{ 0 }
    {
    }

    ZEN_FORCEINLINE constexpr Vector2i::Vector2i(const int32_t value) noexcept
        : Vector2i{ value, value }
    {
    }

    ZEN_FORCEINLINE constexpr Vector2i::Vector2i(const int32_t x, const int32_t y) noexcept
        : _x{ x }
        , _y{ y }
    {
    }

    ZEN_FORCEINLINE Vector2i Vector2i::operator-() const noexcept
    {
        return{ -_x, -_y };
    }

    ZEN_FORCEINLINE Vector2i Vector2i::operator+(const Vector2i& v) const noexcept
    {
        return{ _x + v._x, _y + v._y };
    }


    ZEN_FORCEINLINE Vector2i Vector2i::operator-(const Vector2i& v) const noexcept
    {
        return{ _x - v._x, _y - v._y };
    }

    ZEN_FORCEINLINE Vector2i Vector2i::operator*(const Vector2i& v) const noexcept
    {
        return{ _x * v._x, _y * v._y };
    }

    ZEN_FORCEINLINE Vector2i Vector2i::operator*(const int32_t scale) const noexcept
    {
        return{ _x * scale, _y * scale };
    }

    ZEN_FORCEINLINE Vector2i Vector2i::operator/(const Vector2i& v) const noexcept
    {
        return{ _x / v._x, _y / v._y };
    }

    ZEN_FORCEINLINE bool Vector2i::operator==(const Vector2i& v) const noexcept
    {
        return (_x == v._x && _y == v._y);
    }

    ZEN_FORCEINLINE bool Vector2i::operator!=(const Vector2i& v) const noexcept
    {
        return (_x != v._x || _y != v._y);
    }

    ZEN_FORCEINLINE int32_t& Vector2i::operator[](const int32_t index) noexcept
    {
        ZEN_EXPECTS_MSG(0 <= index && index <= 1, u8"IndexOutOfRange: index=%d", index);
        return index == 0 ? _x : _y;
    }

    ZEN_FORCEINLINE int32_t Vector2i::operator[](const int32_t index) const noexcept
    {
        ZEN_EXPECTS_MSG(0 <= index && index <= 1, u8"IndexOutOfRange: index=%d", index);
        return index == 0 ? _x : _y;
    }

    ZEN_FORCEINLINE Vector2i& Vector2i::operator+=(const Vector2i& v) noexcept
    {
        _x += v._x;
        _y += v._y;
        return *this;
    }

    ZEN_FORCEINLINE Vector2i& Vector2i::operator-=(const Vector2i& v) noexcept
    {
        _x -= v._x;
        _y -= v._y;
        return *this;
    }

    ZEN_FORCEINLINE Vector2i& Vector2i::operator*=(const Vector2i& v) noexcept
    {
        _x *= v._x;
        _y *= v._y;
        return *this;
    }

    ZEN_FORCEINLINE Vector2i& Vector2i::operator/=(const Vector2i& v) noexcept
    {
        _x /= v._x;
        _y /= v._y;
        return *this;
    }

    ZEN_FORCEINLINE Vector2i operator*(const int32_t scale, const Vector2i& v) noexcept
    {
        return{ v * scale };
    }

    ZEN_FORCEINLINE constexpr int32_t Vector2i::GetX() const noexcept
    {
        return _x;
    }

    ZEN_FORCEINLINE constexpr int32_t Vector2i::GetY() const noexcept
    {
        return _y;
    }

    ZEN_FORCEINLINE constexpr void Vector2i::SetX(const int32_t x) noexcept
    {
        _x = x;
    }

    ZEN_FORCEINLINE constexpr void Vector2i::SetY(const int32_t y) noexcept
    {
        _y = y;
    }
}
