#pragma once
#include <ZnMinimalCore/AssertionMacros.h>
#include <cstdint>
#include <bit>

namespace zen
{


	struct [[nodiscard]] alignas(16) LinearColor final
	{
	public:
		LinearColor() = default;

		/**
		* @brief 各色の成分で初期化するコンストラクタ
		*
		* @param r 赤
		* @param g 緑
		* @param b 青
		* @param a 透明度
		*/
		LinearColor(float r, float g, float b, float a) noexcept;

		void SetR(float r) noexcept { _r = r; }
		void SetG(float g) noexcept { _g = g; }
		void SetB(float b) noexcept { _b = b; }
		void SetA(float a) noexcept { _a = a; }

		[[nodiscard]] float GetR() const noexcept { return _r; }
		[[nodiscard]] float GetG() const noexcept { return _g; }
		[[nodiscard]] float GetB() const noexcept { return _b; }
		[[nodiscard]] float GetA() const noexcept { return _a; }

	private:
		union
		{
			struct
			{
				float _r, _g, _b, _a;
			};
			float _rgba[4];
		};
		
	};

	struct Color final
	{
	public:
		[[nodiscard]]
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

		friend constexpr bool operator ==(Color lhs, Color rhs) noexcept;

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
			uint8_t _bgra[4];
		};
	};

	inline LinearColor::LinearColor(float r, float g, float b, float a) noexcept
		: _b{ b }
		, _g{ g }
		, _r{ r }
		, _a{ a }
	{
	}

	inline constexpr Color::Color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept
		: _b{ b }
		, _g{ g }
		, _r{ r }
		, _a{ a }
	{
	}

	constexpr bool operator==(Color lhs, Color rhs) noexcept
	{
		return (std::bit_cast<uint32_t>(lhs) == std::bit_cast<uint32_t>(rhs));
	}
}