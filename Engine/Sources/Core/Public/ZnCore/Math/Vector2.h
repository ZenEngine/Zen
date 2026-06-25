#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/CoreApi.h>
#include <ZnCore/CoreTypes.h>

namespace zen
{
	struct Vector2f final
	{
		constexpr Vector2f() noexcept;
		explicit constexpr Vector2f(float value) noexcept;
		constexpr Vector2f(float x, float y) noexcept;

		Vector2f(const Vector2f& other) noexcept = default;
		Vector2f& operator=(const Vector2f& other) noexcept = default;
		Vector2f(Vector2f&& other) noexcept = default;
		Vector2f& operator=(Vector2f&& other) noexcept = default;
		~Vector2f() noexcept = default;

		[[nodiscard]] constexpr Vector2f operator-() const noexcept;
		[[nodiscard]] constexpr Vector2f operator+(const Vector2f& v) const noexcept;
		[[nodiscard]] constexpr Vector2f operator-(const Vector2f& v) const noexcept;
		[[nodiscard]] constexpr Vector2f operator*(const Vector2f& v) const noexcept;
		[[nodiscard]] constexpr Vector2f operator*(float scale) const noexcept;
		[[nodiscard]] constexpr Vector2f operator/(const Vector2f& v) const noexcept;
		[[nodiscard]] constexpr Vector2f operator/(float scale) const noexcept;

		[[nodiscard]] constexpr bool operator==(const Vector2f& v) const noexcept;
		[[nodiscard]] constexpr bool operator!=(const Vector2f& v) const noexcept;
		float& operator[](int32_t index) noexcept;
		[[nodiscard]] float operator[](int32_t index) const noexcept;

		constexpr Vector2f& operator+=(const Vector2f& v) noexcept;
		constexpr Vector2f& operator-=(const Vector2f& v) noexcept;
		constexpr Vector2f& operator*=(const Vector2f& v) noexcept;
		constexpr Vector2f& operator/=(const Vector2f& v) noexcept;

		friend constexpr Vector2f operator*(float scale, const Vector2f& v) noexcept;

		[[nodiscard]] constexpr float GetX() const noexcept;
		[[nodiscard]] constexpr float GetY() const noexcept;

		constexpr void SetX(float x) noexcept;
		constexpr void SetY(float y) noexcept;

		ZNCORE_API static const Vector2f Zero;
		ZNCORE_API static const Vector2f One;

	private:
		float _x;
		float _y;
	};

	ZEN_FORCEINLINE constexpr Vector2f::Vector2f() noexcept
		: Vector2f{ 0.0f }
	{
	}

	ZEN_FORCEINLINE constexpr Vector2f::Vector2f(const float value) noexcept
		: Vector2f{ value, value }
	{
	}

	ZEN_FORCEINLINE constexpr Vector2f::Vector2f(const float x, const float y) noexcept
		: _x{ x }
		, _y{ y }
	{
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator-() const noexcept
	{
		return { -_x, -_y };
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator+(const Vector2f& v) const noexcept
	{
		return { _x + v._x, _y + v._y };
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator-(const Vector2f& v) const noexcept
	{
		return { _x - v._x, _y - v._y };
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator*(const Vector2f& v) const noexcept
	{
		return { _x * v._x, _y * v._y };
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator*(const float scale) const noexcept
	{
		return { _x * scale, _y * scale };
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator/(const Vector2f& v) const noexcept
	{
		return { _x / v._x, _y / v._y };
	}

	ZEN_FORCEINLINE constexpr Vector2f Vector2f::operator/(const float scale) const noexcept
	{
		const float inverseScale{ 1.0f / scale };
		return { _x * inverseScale, _y * inverseScale };
	}

	ZEN_FORCEINLINE constexpr bool Vector2f::operator==(const Vector2f& v) const noexcept
	{
		return _x == v._x && _y == v._y;
	}

	ZEN_FORCEINLINE constexpr bool Vector2f::operator!=(const Vector2f& v) const noexcept
	{
		return _x != v._x || _y != v._y;
	}

	ZEN_FORCEINLINE float& Vector2f::operator[](const int32_t index) noexcept
	{
		ZEN_EXPECTS_MSG(0 <= index && index <= 1, u8"IndexOutOfRange: index=%d", index);
		return index == 0 ? _x : _y;
	}

	ZEN_FORCEINLINE float Vector2f::operator[](const int32_t index) const noexcept
	{
		ZEN_EXPECTS_MSG(0 <= index && index <= 1, u8"IndexOutOfRange: index=%d", index);
		return index == 0 ? _x : _y;
	}

	ZEN_FORCEINLINE constexpr Vector2f& Vector2f::operator+=(const Vector2f& v) noexcept
	{
		_x += v._x;
		_y += v._y;
		return *this;
	}

	ZEN_FORCEINLINE constexpr Vector2f& Vector2f::operator-=(const Vector2f& v) noexcept
	{
		_x -= v._x;
		_y -= v._y;
		return *this;
	}

	ZEN_FORCEINLINE constexpr Vector2f& Vector2f::operator*=(const Vector2f& v) noexcept
	{
		_x *= v._x;
		_y *= v._y;
		return *this;
	}

	ZEN_FORCEINLINE constexpr Vector2f& Vector2f::operator/=(const Vector2f& v) noexcept
	{
		_x /= v._x;
		_y /= v._y;
		return *this;
	}

	ZEN_FORCEINLINE constexpr Vector2f operator*(const float scale, const Vector2f& v) noexcept
	{
		return v * scale;
	}

	ZEN_FORCEINLINE constexpr float Vector2f::GetX() const noexcept
	{
		return _x;
	}

	ZEN_FORCEINLINE constexpr float Vector2f::GetY() const noexcept
	{
		return _y;
	}

	ZEN_FORCEINLINE constexpr void Vector2f::SetX(const float x) noexcept
	{
		_x = x;
	}

	ZEN_FORCEINLINE constexpr void Vector2f::SetY(const float y) noexcept
	{
		_y = y;
	}
}
