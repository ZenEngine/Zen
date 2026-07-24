#include <ZnCore/Strings/StringCast.h>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <string>
#include <type_traits>

namespace zen::detail
{
	namespace
	{
		constexpr bool IsContinuationByte(const std::uint8_t value)
		{
			return (value & 0xC0u) == 0x80u;
		}

		template<typename Emit>
		bool DecodeUtf8(const std::string_view source, Emit&& emit)
		{
			std::size_t index = 0;
			while (index < source.size())
			{
				const auto first = static_cast<std::uint8_t>(source[index]);
				std::uint32_t codePoint = 0;
				std::size_t sequenceLength = 0;

				if (first <= 0x7Fu)
				{
					codePoint = first;
					sequenceLength = 1;
				}
				else if (first >= 0xC2u && first <= 0xDFu)
				{
					codePoint = first & 0x1Fu;
					sequenceLength = 2;
				}
				else if (first >= 0xE0u && first <= 0xEFu)
				{
					codePoint = first & 0x0Fu;
					sequenceLength = 3;
				}
				else if (first >= 0xF0u && first <= 0xF4u)
				{
					codePoint = first & 0x07u;
					sequenceLength = 4;
				}
				else
				{
					return false;
				}

				if (sequenceLength > source.size() - index)
				{
					return false;
				}

				for (std::size_t offset = 1; offset < sequenceLength; ++offset)
				{
					const auto continuation = static_cast<std::uint8_t>(source[index + offset]);
					if (!IsContinuationByte(continuation))
					{
						return false;
					}
					codePoint = (codePoint << 6u) | (continuation & 0x3Fu);
				}

				const bool isOverlong =
					(sequenceLength == 2 && codePoint < 0x80u)
					|| (sequenceLength == 3 && codePoint < 0x800u)
					|| (sequenceLength == 4 && codePoint < 0x10000u);
				if (isOverlong
					|| (codePoint >= 0xD800u && codePoint <= 0xDFFFu)
					|| codePoint > 0x10FFFFu)
				{
					return false;
				}

				emit(codePoint);
				index += sequenceLength;
			}

			return true;
		}

		void AppendWide(const std::uint32_t codePoint, std::wstring& output)
		{
			static_assert(sizeof(wchar_t) == 2 || sizeof(wchar_t) == 4);
			if constexpr (sizeof(wchar_t) == 2)
			{
				if (codePoint <= 0xFFFFu)
				{
					output.push_back(static_cast<wchar_t>(codePoint));
					return;
				}

				const std::uint32_t adjusted = codePoint - 0x10000u;
				output.push_back(static_cast<wchar_t>(0xD800u + (adjusted >> 10u)));
				output.push_back(static_cast<wchar_t>(0xDC00u + (adjusted & 0x3FFu)));
			}
			else
			{
				output.push_back(static_cast<wchar_t>(codePoint));
			}
		}

		template<typename OutputChar>
		void AppendUtf8(const std::uint32_t codePoint, std::basic_string<OutputChar>& output)
		{
			const auto append = [&output](const std::uint8_t value)
			{
				output.push_back(static_cast<OutputChar>(value));
			};

			if (codePoint <= 0x7Fu)
			{
				append(static_cast<std::uint8_t>(codePoint));
			}
			else if (codePoint <= 0x7FFu)
			{
				append(static_cast<std::uint8_t>(0xC0u | (codePoint >> 6u)));
				append(static_cast<std::uint8_t>(0x80u | (codePoint & 0x3Fu)));
			}
			else if (codePoint <= 0xFFFFu)
			{
				append(static_cast<std::uint8_t>(0xE0u | (codePoint >> 12u)));
				append(static_cast<std::uint8_t>(0x80u | ((codePoint >> 6u) & 0x3Fu)));
				append(static_cast<std::uint8_t>(0x80u | (codePoint & 0x3Fu)));
			}
			else
			{
				append(static_cast<std::uint8_t>(0xF0u | (codePoint >> 18u)));
				append(static_cast<std::uint8_t>(0x80u | ((codePoint >> 12u) & 0x3Fu)));
				append(static_cast<std::uint8_t>(0x80u | ((codePoint >> 6u) & 0x3Fu)));
				append(static_cast<std::uint8_t>(0x80u | (codePoint & 0x3Fu)));
			}
		}

		template<typename OutputChar>
		bool ConvertWideToUtf8(const std::wstring_view source, std::basic_string<OutputChar>& output)
		{
			static_assert(sizeof(wchar_t) == 2 || sizeof(wchar_t) == 4);
			output.clear();
			output.reserve(source.size());

			using UnsignedWide = std::make_unsigned_t<wchar_t>;
			for (std::size_t index = 0; index < source.size(); ++index)
			{
				std::uint32_t codePoint = static_cast<UnsignedWide>(source[index]);

				if constexpr (sizeof(wchar_t) == 2)
				{
					if (codePoint >= 0xD800u && codePoint <= 0xDBFFu)
					{
						if (++index >= source.size())
						{
							output.clear();
							return false;
						}

						const std::uint32_t low = static_cast<UnsignedWide>(source[index]);
						if (low < 0xDC00u || low > 0xDFFFu)
						{
							output.clear();
							return false;
						}

						codePoint = 0x10000u + ((codePoint - 0xD800u) << 10u) + (low - 0xDC00u);
					}
					else if (codePoint >= 0xDC00u && codePoint <= 0xDFFFu)
					{
						output.clear();
						return false;
					}
				}
				else
				{
					if ((codePoint >= 0xD800u && codePoint <= 0xDFFFu) || codePoint > 0x10FFFFu)
					{
						output.clear();
						return false;
					}
				}

				AppendUtf8(codePoint, output);
			}

			return true;
		}

		bool ConvertUtf8ToWide(const std::string_view source, std::wstring& output)
		{
			output.clear();
			output.reserve(source.size());
			if (!DecodeUtf8(source, [&output](const std::uint32_t codePoint)
				{
					AppendWide(codePoint, output);
				}))
			{
				output.clear();
				return false;
			}
			return true;
		}
	}

	bool ConvertString(const std::string_view source, std::wstring& result)
	{
		return ConvertUtf8ToWide(source, result);
	}

	bool ConvertString(const std::wstring_view source, std::string& result)
	{
		return ConvertWideToUtf8(source, result);
	}

	bool ConvertString(const std::u8string_view source, std::wstring& result)
	{
		const auto bytes = std::string_view(reinterpret_cast<const char*>(source.data()), source.size());
		return ConvertUtf8ToWide(bytes, result);
	}

	bool ConvertString(const std::wstring_view source, std::u8string& result)
	{
		return ConvertWideToUtf8(source, result);
	}
}
