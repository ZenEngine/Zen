#pragma once

#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>

#include <array>
#include <charconv>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <utility>

namespace zen
{
	enum class FormatValueType : uint8_t
	{
		String,
		Boolean,
		SignedInteger,
		UnsignedInteger,
		FloatingPoint,
		Pointer,
	};

	struct FormatFieldView final
	{
		Utf8StringView name;
		Utf8StringView value;
		FormatValueType type;
	};

	namespace FormatDetail
	{
		struct FormatSpec final
		{
			int width{ 0 };
			int precision{ -1 };
			char8_t presentation{ 0 };
			bool zeroPad{ false };
		};

		[[nodiscard]] constexpr bool IsDigit(const char8_t value) noexcept
		{
			return value >= u8'0' && value <= u8'9';
		}

		// 書式文字列の誤りをコンパイル時に知らせる。constexpr でない関数を consteval の中で呼ぶと、その評価がコンパイルエラーになり、
		// エラーに関数名(= 誤りの内容)が出る。throw は例外を切った構成(エンジン既定)では clang が受け付けない。定義は持たない(呼ばれない)。
		void UnmatchedOpenBraceInFormatString();
		void UnmatchedCloseBraceInFormatString();
		void FormatArgumentCountDoesNotMatchTemplate();

		template<typename... Args>
		class FormatString final
		{
		public:
			template<size_t N>
			consteval FormatString(const char8_t (&text)[N])
				: _data{ text }
				, _size{ N - 1 }
			{
				size_t argumentCount{ 0 };
				for (size_t index{ 0 }; index < _size; ++index)
				{
					if (text[index] == u8'{')
					{
						if (index + 1 < _size && text[index + 1] == u8'{')
						{
							++index;
							continue;
						}
						++argumentCount;
						while (index < _size && text[index] != u8'}')
						{
							++index;
						}
						if (index == _size)
						{
							UnmatchedOpenBraceInFormatString();
						}
					}
					else if (text[index] == u8'}')
					{
						if (index + 1 < _size && text[index + 1] == u8'}')
						{
							++index;
							continue;
						}
						UnmatchedCloseBraceInFormatString();
					}
				}
				if (argumentCount != sizeof...(Args))
				{
					FormatArgumentCountDoesNotMatchTemplate();
				}
			}

			[[nodiscard]] constexpr const char8_t* Data() const noexcept { return _data; }
			[[nodiscard]] constexpr size_t Size() const noexcept { return _size; }

		private:
			const char8_t* _data;
			size_t _size;
		};

		template<size_t Capacity, size_t MaxFields>
		class FormatBuffer final
		{
		public:
			void Append(const char8_t* data, const size_t length) noexcept
			{
				const size_t available{ Capacity - _length };
				const size_t writeLength{ length < available ? length : available };
				for (size_t index{ 0 }; index < writeLength; ++index)
				{
					_data[_length + index] = data[index];
				}
				_length += writeLength;
				_truncated |= writeLength != length;
				_data[_length] = u8'\0';
			}

			void PushBack(const char8_t value) noexcept
			{
				Append(&value, 1);
			}

			void BeginField(const Utf8StringView name, const FormatValueType type) noexcept
			{
				if (_fieldCount >= MaxFields)
				{
					_truncated = true;
					return;
				}
				_fields[_fieldCount] = FieldStorage{
					.name = name,
					.valueOffset = _length,
					.valueLength = 0,
					.type = type,
				};
			}

			void EndField() noexcept
			{
				if (_fieldCount >= MaxFields)
				{
					return;
				}
				_fields[_fieldCount].valueLength =
					_length - _fields[_fieldCount].valueOffset;
				++_fieldCount;
			}

			[[nodiscard]] Utf8StringView ToView() const noexcept
			{
				return Utf8StringView{ _data.data(), _length };
			}

			[[nodiscard]] size_t FieldCount() const noexcept { return _fieldCount; }
			[[nodiscard]] bool WasTruncated() const noexcept { return _truncated; }

			[[nodiscard]] FormatFieldView GetField(const size_t index) const noexcept
			{
				const FieldStorage& field{ _fields[index] };
				return FormatFieldView{
					.name = field.name,
					.value = Utf8StringView{
						_data.data() + field.valueOffset,
						field.valueLength },
					.type = field.type,
				};
			}

		private:
			struct FieldStorage final
			{
				Utf8StringView name;
				size_t valueOffset;
				size_t valueLength;
				FormatValueType type;
			};

			std::array<char8_t, Capacity + 1> _data{};
			std::array<FieldStorage, MaxFields> _fields{};
			size_t _length{ 0 };
			size_t _fieldCount{ 0 };
			bool _truncated{ false };
		};

		[[nodiscard]] inline FormatSpec ParseSpec(const Utf8StringView spec) noexcept
		{
			FormatSpec result{};
			size_t index{ 0 };
			if (index < spec.Len() && spec[index] == u8'0')
			{
				result.zeroPad = true;
				++index;
			}
			while (index < spec.Len() && IsDigit(spec[index]))
			{
				result.width = result.width * 10 + static_cast<int>(spec[index] - u8'0');
				++index;
			}
			if (index < spec.Len() && spec[index] == u8'.')
			{
				++index;
				result.precision = 0;
				while (index < spec.Len() && IsDigit(spec[index]))
				{
					result.precision =
						result.precision * 10 + static_cast<int>(spec[index] - u8'0');
					++index;
				}
			}
			if (index < spec.Len())
			{
				result.presentation = spec[index];
			}
			return result;
		}

		template<size_t Capacity, size_t MaxFields>
		void AppendPadded(
			FormatBuffer<Capacity, MaxFields>& output,
			const char* begin,
			const char* end,
			const FormatSpec spec) noexcept
		{
			const size_t length{ static_cast<size_t>(end - begin) };
			const size_t width{ spec.width > 0 ? static_cast<size_t>(spec.width) : 0 };
			const char8_t padding{ spec.zeroPad ? u8'0' : u8' ' };
			for (size_t index{ length }; index < width; ++index)
			{
				output.PushBack(padding);
			}
			output.Append(reinterpret_cast<const char8_t*>(begin), length);
		}

		template<typename T>
		[[nodiscard]] constexpr FormatValueType ValueType() noexcept
		{
			using Value = std::remove_cvref_t<T>;
			if constexpr (std::same_as<Value, bool>)
				return FormatValueType::Boolean;
			else if constexpr (
				std::is_pointer_v<Value>
				&& (std::same_as<std::remove_cv_t<std::remove_pointer_t<Value>>, char8_t>
					|| std::same_as<std::remove_cv_t<std::remove_pointer_t<Value>>, char>))
				return FormatValueType::String;
			else if constexpr (std::is_enum_v<Value>)
				return ValueType<std::underlying_type_t<Value>>();
			else if constexpr (std::signed_integral<Value>)
				return FormatValueType::SignedInteger;
			else if constexpr (std::unsigned_integral<Value>)
				return FormatValueType::UnsignedInteger;
			else if constexpr (std::floating_point<Value>)
				return FormatValueType::FloatingPoint;
			else if constexpr (std::is_pointer_v<Value>)
				return FormatValueType::Pointer;
			else
				return FormatValueType::String;
		}

		template<size_t Capacity, size_t MaxFields, typename T>
		void AppendValue(
			FormatBuffer<Capacity, MaxFields>& output,
			T&& value,
			const FormatSpec spec) noexcept
		{
			using Value = std::remove_cvref_t<T>;
			char buffer[128]{};

			if constexpr (std::same_as<Value, bool>)
			{
				const char8_t* text{ value ? u8"true" : u8"false" };
				output.Append(text, value ? 4 : 5);
			}
			else if constexpr (std::is_enum_v<Value>)
			{
				AppendValue(output, static_cast<std::underlying_type_t<Value>>(value), spec);
			}
			else if constexpr (std::integral<Value>)
			{
				const int base{ spec.presentation == u8'x' || spec.presentation == u8'X' ? 16 : 10 };
				const auto result{ std::to_chars(buffer, buffer + sizeof(buffer), value, base) };
				if (result.ec == std::errc{})
				{
					if (spec.presentation == u8'X')
					{
						for (char* character{ buffer }; character != result.ptr; ++character)
						{
							if (*character >= 'a' && *character <= 'f')
								*character = static_cast<char>(*character - 'a' + 'A');
						}
					}
					AppendPadded(output, buffer, result.ptr, spec);
				}
			}
			else if constexpr (std::floating_point<Value>)
			{
				const std::chars_format format{
					spec.presentation == u8'f'
						? std::chars_format::fixed
						: std::chars_format::general };
				const auto result{
					spec.precision >= 0
						? std::to_chars(buffer, buffer + sizeof(buffer), value, format, spec.precision)
						: std::to_chars(buffer, buffer + sizeof(buffer), value, format)
				};
				if (result.ec == std::errc{})
					AppendPadded(output, buffer, result.ptr, spec);
			}
			else if constexpr (std::same_as<Value, Utf8StringView>)
			{
				output.Append(value.GetData(), value.Len());
			}
			else if constexpr (std::same_as<Value, Utf8String>)
			{
				output.Append(value.GetData(), value.Len());
			}
			else if constexpr (std::is_convertible_v<T, Utf8StringView>)
			{
				const Utf8StringView view{ std::forward<T>(value) };
				output.Append(view.GetData(), view.Len());
			}
			else if constexpr (
				std::is_pointer_v<Value>
				&& std::same_as<std::remove_cv_t<std::remove_pointer_t<Value>>, char8_t>)
			{
				const Utf8StringView view{ value ? value : u8"<null>" };
				output.Append(view.GetData(), view.Len());
			}
			else if constexpr (
				std::is_pointer_v<Value>
				&& std::same_as<std::remove_cv_t<std::remove_pointer_t<Value>>, char>)
			{
				const char* text{ value ? value : "<null>" };
				while (*text)
				{
					output.PushBack(static_cast<char8_t>(*text));
					++text;
				}
			}
			else if constexpr (std::is_pointer_v<Value>)
			{
				const uintptr_t address{ reinterpret_cast<uintptr_t>(value) };
				const auto result{ std::to_chars(buffer, buffer + sizeof(buffer), address, 16) };
				output.Append(u8"0x", 2);
				if (result.ec == std::errc{})
				{
					output.Append(
						reinterpret_cast<const char8_t*>(buffer),
						static_cast<size_t>(result.ptr - buffer));
				}
			}
			else
			{
				static_assert(std::is_same_v<Value, void>, "Type is not supported by Zen formatting.");
			}
		}

		template<size_t Index = 0, typename Tuple, typename Function>
		void VisitTuple(Tuple&& tuple, const size_t requestedIndex, Function&& function)
		{
			if constexpr (Index < std::tuple_size_v<std::remove_reference_t<Tuple>>)
			{
				if (Index == requestedIndex)
				{
					function(std::get<Index>(std::forward<Tuple>(tuple)));
					return;
				}
				VisitTuple<Index + 1>(
					std::forward<Tuple>(tuple),
					requestedIndex,
					std::forward<Function>(function));
			}
		}
	}

	template<size_t Capacity = 2048, size_t MaxFields = 16>
	using FormattedUtf8 = FormatDetail::FormatBuffer<Capacity, MaxFields>;

	template<size_t Capacity = 2048, size_t MaxFields = 16, typename... Args>
	[[nodiscard]] FormattedUtf8<Capacity, MaxFields> FormatStructured(
		FormatDetail::FormatString<std::type_identity_t<Args>...> format,
		Args&&... args) noexcept
	{
		FormattedUtf8<Capacity, MaxFields> output{};
		auto arguments{ std::forward_as_tuple(std::forward<Args>(args)...) };
		size_t argumentIndex{ 0 };
		size_t literalStart{ 0 };

		for (size_t index{ 0 }; index < format.Size(); ++index)
		{
			const char8_t character{ format.Data()[index] };
			if (character != u8'{' && character != u8'}')
				continue;

			if (index + 1 < format.Size() && format.Data()[index + 1] == character)
			{
				output.Append(format.Data() + literalStart, index - literalStart);
				output.PushBack(character);
				++index;
				literalStart = index + 1;
				continue;
			}
			if (character == u8'}')
				continue;

			output.Append(format.Data() + literalStart, index - literalStart);
			const size_t fieldStart{ index + 1 };
			size_t fieldEnd{ fieldStart };
			size_t specStart{ format.Size() };
			while (fieldEnd < format.Size() && format.Data()[fieldEnd] != u8'}')
			{
				if (format.Data()[fieldEnd] == u8':' && specStart == format.Size())
					specStart = fieldEnd + 1;
				++fieldEnd;
			}

			const size_t nameEnd{ specStart == format.Size() ? fieldEnd : specStart - 1 };
			const Utf8StringView name{ format.Data() + fieldStart, nameEnd - fieldStart };
			const Utf8StringView spec{
				specStart == format.Size() ? format.Data() + fieldEnd : format.Data() + specStart,
				specStart == format.Size() ? 0 : fieldEnd - specStart };

			FormatDetail::VisitTuple(
				arguments,
				argumentIndex,
				[&](auto&& value)
				{
					output.BeginField(name, FormatDetail::ValueType<decltype(value)>());
					FormatDetail::AppendValue(
						output,
						std::forward<decltype(value)>(value),
						FormatDetail::ParseSpec(spec));
					output.EndField();
				});

			++argumentIndex;
			index = fieldEnd;
			literalStart = fieldEnd + 1;
		}

		output.Append(format.Data() + literalStart, format.Size() - literalStart);
		return output;
	}

	template<typename... Args>
	[[nodiscard]] Utf8String Format(
		FormatDetail::FormatString<std::type_identity_t<Args>...> format,
		Args&&... args)
	{
		const FormattedUtf8<> result{ FormatStructured(format, std::forward<Args>(args)...) };
		return Utf8String{ result.ToView() };
	}
}
