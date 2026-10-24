#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/CoreTypes.h>
#include <ZnCore/AssertionMacros.h>
#include "SimdVector.h"
#include <bit>

namespace zen
{
	struct Color;
	struct alignas(ZEN_VECTOR_ALIGNMENT) LinearColor final
	{
	public:
		LinearColor() = default;
		explicit LinearColor(Forceinit_t) noexcept;
		/**
		* @brief 各色の成分で初期化するコンストラクタ
		*
		* @param r 赤
		* @param g 緑
		* @param b 青
		* @param a 透明度
		*/
		LinearColor(float r, float g, float b, float a = 1.0f) noexcept;

		void SetR(float r) noexcept { _r = r; }
		void SetG(float g) noexcept { _g = g; }
		void SetB(float b) noexcept { _b = b; }
		void SetA(float a) noexcept { _a = a; }

		[[nodiscard]] float GetR() const noexcept { return _r; }
		[[nodiscard]] float GetG() const noexcept { return _g; }
		[[nodiscard]] float GetB() const noexcept { return _b; }
		[[nodiscard]] float GetA() const noexcept { return _a; }

		[[nodiscard]] bool operator==(const LinearColor& c) const noexcept;
		[[nodiscard]] bool operator!=(const LinearColor& c) const noexcept;

		ZNCORE_API static LinearColor FromSrgb(const Color& srgbColor);

		/**
		* sRGB(表示用 = デザインツールや HEX の値)の float 0-1 から作る。RGB は sRGB → リニアへ変換、
		* アルファは変換しない(アルファは色空間を持たない)。
		*/
		[[nodiscard]] ZNCORE_API static LinearColor FromSrgb(float r, float g, float b, float a = 1.0f) noexcept;

		/**
		* sRGB の 8bit へ(RGB はリニア → sRGB へ変換、アルファはそのまま量子化。どちらも [0,1] にクランプ)。
		* 8bit はリニアを保持する精度が無いので、8bit 化は必ずここを通して sRGB で詰める。
		*/
		[[nodiscard]] ZNCORE_API Color ToSrgbColor() const noexcept;

	private:
		static float SrgbToLinearTable[256];
		union
		{
			struct
			{
				float _r, _g, _b, _a;
			};
			float _rgba[4];
			Simd::Simd4f _value;
		};

	};

	struct Color final
	{
	public:
		Color() = default;

		/**
		* @brief 各成分で初期化するコンストラクタ
		*
		* @param r 赤成分
		* @param g 緑成分
		* @param b 青成分
		* @param a アルファ成分
		*/
		[[nodiscard]]
		constexpr Color(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) noexcept;

		void SetR(uint8_t r) noexcept { _r = r; }
		void SetG(uint8_t g) noexcept { _g = g; }
		void SetB(uint8_t b) noexcept { _b = b; }
		void SetA(uint8_t a) noexcept { _a = a; }

		[[nodiscard]] uint8_t GetR() const noexcept { return _r; }
		[[nodiscard]] uint8_t GetG() const noexcept { return _g; }
		[[nodiscard]] uint8_t GetB() const noexcept { return _b; }
		[[nodiscard]] uint8_t GetA() const noexcept { return _a; }

		[[nodiscard]] constexpr bool operator ==(const Color& c) const noexcept;
		[[nodiscard]] constexpr bool operator !=(const Color& c) const noexcept;

	private:
		union
		{
			struct
			{
				uint8_t _r;	///< 赤成分
				uint8_t _g;	///< 緑成分
				uint8_t _b;	///< 青成分
				uint8_t _a;	///< 透明度
			};
			uint8_t _rgba[4];
		};
	};
	static_assert(std::endian::native == std::endian::little, "Only little-endian supported");

	inline LinearColor::LinearColor(Forceinit_t) noexcept
		: LinearColor{ 0.0f, 0.0f, 0.0f, 0.0f }
	{
	}

	inline LinearColor::LinearColor(float r, float g, float b, float a) noexcept
		: _b{ b }
		, _g{ g }
		, _r{ r }
		, _a{ a }
	{
	}

	inline bool LinearColor::operator==(const LinearColor& c) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareEq(_value, c._value)) == 0x0f);
	}

	inline bool LinearColor::operator!=(const LinearColor& c) const noexcept
	{
		return (Simd::Bitmask(Simd::CompareNeq(_value, c._value)) != 0x00);
	}

	inline constexpr Color::Color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept
		: _b{ b }
		, _g{ g }
		, _r{ r }
		, _a{ a }
	{
	}

	inline constexpr bool Color::operator==(const Color& c) const noexcept
	{
		return (std::bit_cast<uint32_t>(*this) == std::bit_cast<uint32_t>(c));
	}

	inline constexpr bool Color::operator!=(const Color& c) const noexcept
	{
		return (std::bit_cast<uint32_t>(*this) != std::bit_cast<uint32_t>(c));
	}
}