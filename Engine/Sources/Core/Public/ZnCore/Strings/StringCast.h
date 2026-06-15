#pragma once

#include <ZnCore/CoreApi.h>

#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>

#include <string>
#include <string_view>
#include <type_traits>

namespace zen
{
	namespace detail
	{
		ZNCORE_API bool ConvertString(std::string_view source, std::wstring& result);
		ZNCORE_API bool ConvertString(std::wstring_view source, std::string& result);
		ZNCORE_API bool ConvertString(std::u8string_view source, std::wstring& result);
		ZNCORE_API bool ConvertString(std::wstring_view source, std::u8string& result);

		inline bool ConvertString(std::string_view source, std::u8string& result)
		{
			result.assign(
				reinterpret_cast<const char8_t*>(source.data()),
				reinterpret_cast<const char8_t*>(source.data() + source.size()));
			return true;
		}

		inline bool ConvertString(std::u8string_view source, std::string& result)
		{
			result.assign(
				reinterpret_cast<const char*>(source.data()),
				reinterpret_cast<const char*>(source.data() + source.size()));
			return true;
		}
	}

	template<typename ToChar>
	class TStringCast final
	{
	public:
		template<typename FromChar>
		explicit TStringCast(std::basic_string_view<FromChar> source)
		{
			if constexpr (std::is_same_v<ToChar, FromChar>)
			{
				_result.assign(source);
			}
			else
			{
				_valid = detail::ConvertString(source, _result);
			}
		}

		[[nodiscard]] const ToChar* Get() const { return _result.c_str(); }
		[[nodiscard]] const ToChar* operator*() const { return Get(); }
		[[nodiscard]] size_t Length() const { return _result.size(); }
		[[nodiscard]] bool IsValid() const { return _valid; }
		[[nodiscard]] std::basic_string_view<ToChar> View() const { return _result; }

	private:
		std::basic_string<ToChar> _result;
		bool _valid{ true };
	};

	template<typename ToChar, typename FromChar>
	[[nodiscard]] TStringCast<ToChar> StrCast(std::basic_string_view<FromChar> source)
	{
		return TStringCast<ToChar>{ source };
	}

	template<typename ToChar, typename FromChar>
	[[nodiscard]] TStringCast<ToChar> StrCast(const std::basic_string<FromChar>& source)
	{
		return StrCast<ToChar>(std::basic_string_view<FromChar>{ source });
	}

	template<typename ToChar, typename FromChar>
	[[nodiscard]] TStringCast<ToChar> StrCast(const FromChar* source)
	{
		return StrCast<ToChar>(
			source ? std::basic_string_view<FromChar>{ source } : std::basic_string_view<FromChar>{});
	}

	//--- 独自の文字列型(TStringView / TString)からの変換。

	template<typename ToChar, typename FromChar>
	[[nodiscard]] TStringCast<ToChar> StrCast(TStringView<FromChar> source)
	{
		return StrCast<ToChar>(std::basic_string_view<FromChar>{ source.GetData(), source.Len() });
	}

	template<typename ToChar, typename FromChar>
	[[nodiscard]] TStringCast<ToChar> StrCast(const TString<FromChar>& source)
	{
		return StrCast<ToChar>(std::basic_string_view<FromChar>{ source.GetData(), source.Len() });
	}
}
