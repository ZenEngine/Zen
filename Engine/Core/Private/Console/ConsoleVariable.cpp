#include <ZnCore/Console/ConsoleVariable.h>
#include <sstream>

namespace zen
{
	// int32_t特殊化
	template<>
	std::string TConsoleVariable<int32_t>::GetString() const
	{
		return std::to_string(_value);
	}

	template<>
	void TConsoleVariable<int32_t>::SetFromString(const std::string& value)
	{
		try
		{
			SetValue(std::stoi(value));
		}
		catch (...)
		{
			// 変換失敗時は無視
		}
	}

	// float特殊化
	template<>
	std::string TConsoleVariable<float>::GetString() const
	{
		return std::to_string(_value);
	}

	template<>
	void TConsoleVariable<float>::SetFromString(const std::string& value)
	{
		try
		{
			SetValue(std::stof(value));
		}
		catch (...)
		{
			// 変換失敗時は無視
		}
	}

	// bool特殊化
	template<>
	std::string TConsoleVariable<bool>::GetString() const
	{
		return _value ? "true" : "false";
	}

	template<>
	void TConsoleVariable<bool>::SetFromString(const std::string& value)
	{
		if (value == "true" || value == "1")
		{
			SetValue(true);
		}
		else if (value == "false" || value == "0")
		{
			SetValue(false);
		}
	}

	// std::string特殊化
	template<>
	std::string TConsoleVariable<std::string>::GetString() const
	{
		return _value;
	}

	template<>
	void TConsoleVariable<std::string>::SetFromString(const std::string& value)
	{
		SetValue(value);
	}
}
