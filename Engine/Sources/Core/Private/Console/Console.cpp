#include <ZnCore/Console/Console.h>
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>

namespace zen
{
	namespace
	{
		[[nodiscard]] String ToLower(StringView text)
		{
			String result{ text };
			std::transform(result.begin(), result.end(), result.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}

		[[nodiscard]] bool EqualsIgnoreCase(StringView a, const char* b)
		{
			return ToLower(a) == ToLower(StringView{ b });
		}

		[[nodiscard]] bool ParseBool(StringView text, bool& outValue)
		{
			const String lower{ ToLower(text) };
			if (lower == "1" || lower == "true" || lower == "on") { outValue = true; return true; }
			if (lower == "0" || lower == "false" || lower == "off") { outValue = false; return true; }
			return false;
		}
	}

	//----------------------------------------------------------------------
	// ICVar
	//----------------------------------------------------------------------

	ICVar::ICVar(const char* name, const char* help, CVarFlags flags, CVarType type)
		: _name{ name }
		, _help{ help }
		, _flags{ flags }
		, _type{ type }
	{
		ConsoleRegistry::Get().RegisterCVar(this);
	}

	//----------------------------------------------------------------------
	// TCVar<T>
	//----------------------------------------------------------------------

	template<typename T>
	String TCVar<T>::GetValueString() const
	{
		const T value{ Get() };
		char buffer[32];
		if constexpr (std::is_same_v<T, bool>)
		{
			return value ? String{ "true" } : String{ "false" };
		}
		else if constexpr (std::is_same_v<T, float>)
		{
			std::snprintf(buffer, sizeof(buffer), "%g", value);
			return String{ buffer };
		}
		else
		{
			std::snprintf(buffer, sizeof(buffer), "%d", value);
			return String{ buffer };
		}
	}

	template<typename T>
	bool TCVar<T>::SetFromString(StringView value, CVarSetBy setBy)
	{
		if (IsReadOnly() && setBy == CVarSetBy::Console)
		{
			return false;
		}

		T parsed{};
		if constexpr (std::is_same_v<T, bool>)
		{
			if (!ParseBool(value, parsed))
			{
				return false;
			}
		}
		else if constexpr (std::is_same_v<T, float>)
		{
			const String temp{ value };
			char* end{ nullptr };
			parsed = std::strtof(temp.c_str(), &end);
			if (end == temp.c_str())
			{
				return false;
			}
		}
		else
		{
			const auto result{ std::from_chars(value.data(), value.data() + value.size(), parsed) };
			if (result.ec != std::errc{})
			{
				return false;
			}
		}

		Set(parsed, setBy);
		return true;
	}

	// 明示的インスタンス化(.cpp内に定義を閉じるため)。
	template class TCVar<int32_t>;
	template class TCVar<float>;
	template class TCVar<bool>;

	//----------------------------------------------------------------------
	// CVarString
	//----------------------------------------------------------------------

	bool CVarString::SetFromString(StringView value, CVarSetBy setBy)
	{
		if (IsReadOnly() && setBy == CVarSetBy::Console)
		{
			return false;
		}
		if (static_cast<uint8_t>(setBy) < static_cast<uint8_t>(_setBy))
		{
			return false;
		}
		_setBy = setBy;
		_value = String{ value };
		return true;
	}

	//----------------------------------------------------------------------
	// ConsoleCommand
	//----------------------------------------------------------------------

	ConsoleCommand::ConsoleCommand(const char* name, const char* help, Callback callback)
		: _name{ name }
		, _help{ help }
		, _callback{ std::move(callback) }
	{
		ConsoleRegistry::Get().RegisterCommand(this);
	}

	//----------------------------------------------------------------------
	// ConsoleRegistry
	//----------------------------------------------------------------------

	ConsoleRegistry& ConsoleRegistry::Get()
	{
		static ConsoleRegistry s_instance{};
		return s_instance;
	}

	void ConsoleRegistry::RegisterCVar(ICVar* cvar)
	{
		_cvars.push_back(cvar);
	}

	void ConsoleRegistry::RegisterCommand(ConsoleCommand* command)
	{
		_commands.push_back(command);
	}

	ICVar* ConsoleRegistry::FindCVar(StringView name) const
	{
		for (ICVar* cvar : _cvars)
		{
			if (EqualsIgnoreCase(name, cvar->GetName()))
			{
				return cvar;
			}
		}
		return nullptr;
	}

	ConsoleCommand* ConsoleRegistry::FindCommand(StringView name) const
	{
		for (ConsoleCommand* command : _commands)
		{
			if (EqualsIgnoreCase(name, command->GetName()))
			{
				return command;
			}
		}
		return nullptr;
	}

	String ConsoleRegistry::Execute(StringView commandLine, CVarSetBy setBy)
	{
		// 空白でトークン分割。
		std::vector<StringView> tokens{};
		size_t i{ 0 };
		while (i < commandLine.size())
		{
			while (i < commandLine.size() && std::isspace(static_cast<unsigned char>(commandLine[i]))) { ++i; }
			const size_t start{ i };
			while (i < commandLine.size() && !std::isspace(static_cast<unsigned char>(commandLine[i]))) { ++i; }
			if (i > start)
			{
				tokens.push_back(commandLine.substr(start, i - start));
			}
		}
		if (tokens.empty())
		{
			return {};
		}

		const StringView name{ tokens[0] };
		const std::span<const StringView> args{ tokens.data() + 1, tokens.size() - 1 };

		if (ICVar* cvar{ FindCVar(name) })
		{
			if (args.empty())
			{
				return String{ cvar->GetName() } + " = " + cvar->GetValueString();
			}
			if (cvar->SetFromString(args[0], setBy))
			{
				return String{ cvar->GetName() } + " = " + cvar->GetValueString();
			}
			return String{ "失敗: '" } + String{ cvar->GetName() } + "' に '" + String{ args[0] } + "' を設定できません(型不一致/ReadOnly/低優先)";
		}

		if (ConsoleCommand* command{ FindCommand(name) })
		{
			command->Execute(args);
			return String{ "実行: " } + command->GetName();
		}

		return String{ "不明なコマンド/変数: " } + String{ name };
	}

	void ConsoleRegistry::ForEachCVar(const std::function<void(ICVar&)>& fn) const
	{
		for (ICVar* cvar : _cvars)
		{
			fn(*cvar);
		}
	}

	void ConsoleRegistry::ForEachCommand(const std::function<void(ConsoleCommand&)>& fn) const
	{
		for (ConsoleCommand* command : _commands)
		{
			fn(*command);
		}
	}

	std::vector<String> ConsoleRegistry::GetCompletions(StringView prefix, size_t maxResults) const
	{
		const String lowerPrefix{ ToLower(prefix) };

		const auto matches = [&lowerPrefix](const char* name)
		{
			const String lowerName{ ToLower(StringView{ name }) };
			return lowerName.compare(0, lowerPrefix.size(), lowerPrefix) == 0;
		};

		std::vector<String> results{};
		for (ICVar* cvar : _cvars)
		{
			if (!cvar->IsHidden() && matches(cvar->GetName()))
			{
				results.emplace_back(cvar->GetName());
			}
		}
		for (ConsoleCommand* command : _commands)
		{
			if (matches(command->GetName()))
			{
				results.emplace_back(command->GetName());
			}
		}

		std::sort(results.begin(), results.end());
		if (results.size() > maxResults)
		{
			results.resize(maxResults);
		}
		return results;
	}
}
