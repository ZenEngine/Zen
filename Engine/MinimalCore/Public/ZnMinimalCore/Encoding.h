#pragma once
#include "StringView.h"
#include <cstdint>

namespace zen
{
	namespace detail
	{
		constexpr uint16_t HighSurrogateStart{ 0xD800 };
		constexpr uint16_t LowSurrogateStart{ 0xDC00 };
		constexpr uint32_t SurrogateMask{ 0xFC00 };

		/// 不正文字の置換Codepoint
		constexpr uint32_t UnicodeReplacementChar{ 0xFFFD };
	}

	template<std::size_t> struct WCharUtf;
	template<> struct WCharUtf<sizeof(char16_t)>
	{
		using utf = char16_t;
	};

	template<> struct WCharUtf<sizeof(char32_t)>
	{
		using utf = char32_t;
	};


	/// 上位ザロケートであればTrueを返します。
	inline constexpr bool IsHighSurrogate(uint16_t codeunit)
	{
		return (codeunit & detail::SurrogateMask) == detail::HighSurrogateStart;
	}

	/// 下位ザロケートであればTrueを返します。
	inline constexpr bool IsLowSurrogate(uint16_t codeunit)
	{
		return (codeunit & detail::SurrogateMask) == detail::LowSurrogateStart;
	}

	/// Unicode scalar valueを取得します。
	inline constexpr uint32_t DecodeSurrogatePair(uint16_t highSurrogate, uint16_t lowSurrogate)
	{
		return ((highSurrogate - detail::HighSurrogateStart) << 10) + (lowSurrogate - detail::LowSurrogateStart) + 0x10000U;
	}

	namespace Encoding
	{
		/// コードポイントからUTF8にエンコードします。
		template<typename Iter>
		void EncodeUtf8(uint32_t codepoint, Iter& outputIter, int32_t& remainingBuffer)
		{
			if (remainingBuffer == 0)
			{
				return;
			}

			if (codepoint < 0x80) [[likely]]
			{
				// ASCII互換
				// 1byte
				*outputIter++ = static_cast<char8_t>(codepoint);
				remainingBuffer -= 1;
			}
			else if (codepoint < 0x800)
			{
				if (remainingBuffer < 2)
				{
					return;
				}

				// 2byte 110xxxxx 10xxxxxx
				*outputIter++ = static_cast<char8_t>(0xC0 | (codepoint >> 6));
				*outputIter++ = static_cast<char8_t>(0x80 | (codepoint & 0x3F));
				remainingBuffer -= 2;
			}
			else if (codepoint < 0x10000)
			{
				if (remainingBuffer < 3)
				{
					return;
				}

				// 3byte 1110xxxx 10xxxxxx 10xxxxxx
				*outputIter++ = static_cast<char8_t>(0xE0 | (codepoint >> 12));
				*outputIter++ = static_cast<char8_t>(0x80 | ((codepoint >> 6) & 0x3F));
				*outputIter++ = static_cast<char8_t>(0x80 | (codepoint & 0x3F));
				remainingBuffer -= 3;
			}
			else if (codepoint < 0x110000)
			{
				if (remainingBuffer < 4)
				{
					return;
				}

				// 4byte 11110xxx 10xxxxxx 10xxxxxx 10xxxxxx
				*outputIter++ = static_cast<char8_t>(0xF0 | (codepoint >> 18));
				*outputIter++ = static_cast<char8_t>(0x80 | ((codepoint >> 12) & 0x3F));
				*outputIter++ = static_cast<char8_t>(0x80 | ((codepoint >> 6) & 0x3F));
				*outputIter++ = static_cast<char8_t>(0x80 | (codepoint & 0x3F));
				remainingBuffer -= 4;
			}
		}

		int32_t ConvertToUtf8(char8_t* dest, int32_t destSize, const char16_t* const src)
		{
			const char16_t* current = src;
			for (;;)
			{
				if (*current == u'\0')
				{
					return static_cast<int32_t>(current - src);
				}

				const uint16_t ch1{ *current };
				if (ch1 < 0x080) [[likely]]
				{
					// 1byte
					if (destSize < 1)
					{
						return -1;
					}
					*dest++ = ch1;
					--destSize;
				}
				else if (ch1 < 0x800)
				{
					if (destSize < 2)
					{
						return -1;
					}
					// 2bytes
					*dest++ = static_cast<char8_t>(0xC0 | (ch1 >> 6));
					*dest++ = static_cast<char8_t>(0x80 | (ch1 & 0x3F));
					destSize -= 2;
				}
				else if (IsHighSurrogate(ch1))
				{
					++current;
					if (*current == u'\0')
					{
						return -1;
					}
					const uint16_t ch2{ *current };
					if (IsLowSurrogate(ch2))
					{
						if (destSize < 4)
						{
							return -1;
						}
						// 4byte
						uint32_t codepoint{ DecodeSurrogatePair(ch1, ch2) };
						*dest++ = static_cast<char8_t>(0xF0 | (codepoint >> 18));
						*dest++ = static_cast<char8_t>(0x80 | ((codepoint >> 12) & 0x3F));
						*dest++ = static_cast<char8_t>(0x80 | ((codepoint >> 6) & 0x3F));
						*dest++ = static_cast<char8_t>(0x80 | (codepoint & 0x3F));
						destSize -= 4;
					}
					else
					{
						// 上位だけザロゲートペアというものは不正なデータ。
						if (destSize < 3)
						{
							return -1;
						}
						// U+FFFD の UTF-8 エンコード: 0xEF 0xBF 0xBD
						*dest++ = static_cast<char8_t>(0xEF);
						*dest++ = static_cast<char8_t>(0xBF);
						*dest++ = static_cast<char8_t>(0xBD);
						destSize -= 3;
						// 次の文字は処理されていないので、ポインタを戻す
						--current;
					}
				}
				else if (IsLowSurrogate(ch1)) // 不正なデータチェック。
				{
					// 下位だけサロゲートペアというものは不正なデータ。
					if (destSize < 3)
					{
						return -1;
					}
					// U+FFFD の UTF-8 エンコード: 0xEF 0xBF 0xBD
					*dest++ = static_cast<char8_t>(0xEF);
					*dest++ = static_cast<char8_t>(0xBF);
					*dest++ = static_cast<char8_t>(0xBD);
					destSize -= 3;
				}
				else
				{
					if (destSize < 3)
					{
						return -1;
					}
					// 3bytes
					*dest++ = static_cast<char8_t>(0xE0 | (ch1 >> 12));
					*dest++ = static_cast<char8_t>(0x80 | ((ch1 >> 6) & 0x3F));
					*dest++ = static_cast<char8_t>(0x80 | (ch1 & 0x3F));
					destSize -= 3;
				}

				++current;
			}
		}
	}
}