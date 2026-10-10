#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/Format.h>
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <system_error>

namespace zen
{
	namespace
	{
		[[nodiscard]] bool ParseBool(StringView text, bool& outValue)
		{
			if (text == u8"1" || text.EqualsIgnoreCase(u8"true") || text.EqualsIgnoreCase(u8"on")) { outValue = true; return true; }
			if (text == u8"0" || text.EqualsIgnoreCase(u8"false") || text.EqualsIgnoreCase(u8"off")) { outValue = false; return true; }
			return false;
		}
	}

	//----------------------------------------------------------------------
	// ICVar
	//----------------------------------------------------------------------

	ICVar::ICVar(const char8_t* name, const char8_t* help, CVarFlags flags, CVarType type)
		: _name{ name }
		, _help{ help }
		, _flags{ flags }
		, _type{ type }
	{
		ConsoleRegistry::Get().RegisterCVar(this);
	}

	bool ICVar::RestoreState(const CVarState& state)
	{
		// 最も強い優先度で値を戻してから、優先度を控えた値へ下げる(SetFromString は優先度を上げる方向にしか動かせない)。
		if (!SetFromString(StringView{ state.value }, CVarSetBy::Console))
		{
			return false;
		}
		_setBy = state.setBy;
		return true;
	}

	ICVar::~ICVar()
	{
		ConsoleRegistry::Get().UnregisterCVar(this);
	}

	//----------------------------------------------------------------------
	// TCVar<T>
	//----------------------------------------------------------------------

	template<typename T>
	String TCVar<T>::GetValueString() const
	{
		const T value{ Get() };
		return Format(u8"{}", value);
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
			const char* cstr{ AsChar(temp.c_str()) };
			char* end{ nullptr };
			errno = 0;
			parsed = std::strtof(cstr, &end);
			if (end == cstr || *end != '\0' || errno == ERANGE)
			{
				return false;
			}
		}
		else
		{
			const char* first{ AsChar(value.data()) };
			const auto result{ std::from_chars(first, first + value.size(), parsed) };
			if (result.ec != std::errc{} || result.ptr != first + value.size())
			{
				return false;
			}
		}

		// 低優先の設定は Set が黙って捨てるので、ここで失敗として返す(値は変わらない。成否を見る呼び出し側のため)。
		if (static_cast<uint8_t>(setBy) < static_cast<uint8_t>(_setBy))
		{
			return false;
		}
		Set(parsed, setBy);
		return true;
	}

	// 明示的インスタンス化(.cpp内に定義を閉じるため)。
	template class ZNCORE_API TCVar<int32_t>;
	template class ZNCORE_API TCVar<float>;
	template class ZNCORE_API TCVar<bool>;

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
		if (_validator && !_validator(value))
		{
			return false; // 形式違い: 値も設定元も変えない
		}
		_setBy = setBy;
		_value = String{ value };
		if (_onChanged)
		{
			_onChanged(*this);
		}
		return true;
	}

	//----------------------------------------------------------------------
	// ConsoleCommand
	//----------------------------------------------------------------------

	ConsoleCommand::ConsoleCommand(const char8_t* name, const char8_t* help, Callback callback)
		: _name{ name }
		, _help{ help }
		, _callback{ std::move(callback) }
	{
		ConsoleRegistry::Get().RegisterCommand(this);
	}

	ConsoleCommand::~ConsoleCommand()
	{
		ConsoleRegistry::Get().UnregisterCommand(this);
	}

	//----------------------------------------------------------------------
	// ConsoleRegistry
	//----------------------------------------------------------------------

	ConsoleRegistry& ConsoleRegistry::Get()
	{
		// 最初の CVar/コマンドのコンストラクタ内で生成される = その後に構築される全オブジェクトより後に
		// 破棄される(同一モジュール内の静的破棄は構築の逆順)。他 DLL の静的 CVar は、その DLL の
		// アンロード時(Core より先)にデストラクタで登録解除される。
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

	namespace
	{
		template<typename T>
		void EraseRegistration(std::vector<T*>& registry, T* object)
		{
			// 登録順(静的初期化順)を保つため swap-remove ではなく erase。登録数は小さく、解除は稀。
			const auto it{ std::find(registry.begin(), registry.end(), object) };
			if (it != registry.end())
			{
				registry.erase(it);
			}
		}
	}

	void ConsoleRegistry::UnregisterCVar(ICVar* cvar)
	{
		EraseRegistration(_cvars, cvar);
	}

	void ConsoleRegistry::UnregisterCommand(ConsoleCommand* command)
	{
		EraseRegistration(_commands, command);
	}

	ICVar* ConsoleRegistry::FindCVar(StringView name) const
	{
		for (ICVar* cvar : _cvars)
		{
			if (name.EqualsIgnoreCase(cvar->GetName()))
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
			if (name.EqualsIgnoreCase(command->GetName()))
			{
				return command;
			}
		}
		return nullptr;
	}

	String ConsoleRegistry::Execute(StringView commandLine, CVarSetBy setBy)
	{
		return ExecuteWithStatus(commandLine, setBy).message;
	}

	ConsoleRegistry::ExecuteResult ConsoleRegistry::ExecuteWithStatus(StringView commandLine, CVarSetBy setBy)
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
			return ExecuteResult{ .message = {}, .succeeded = true };
		}

		const StringView name{ tokens[0] };
		const zen::Span<const StringView> args{ tokens.data() + 1, tokens.size() - 1 };

		if (ICVar* cvar{ FindCVar(name) })
		{
			if (args.empty() || cvar->SetFromString(args[0], setBy))
			{
				return ExecuteResult{ .message = String{ cvar->GetName() } + u8" = " + cvar->GetValueString(), .succeeded = true };
			}
			return ExecuteResult{ .message = String{ u8"失敗: '" } + String{ cvar->GetName() } + u8"' に '" + String{ args[0] }
				+ u8"' を設定できません(型不一致/ReadOnly/低優先)", .succeeded = false };
		}

		if (ConsoleCommand* command{ FindCommand(name) })
		{
			command->Execute(args);
			return ExecuteResult{ .message = String{ u8"実行: " } + command->GetName(), .succeeded = true };
		}

		return ExecuteResult{ .message = String{ u8"不明なコマンド/変数: " } + String{ name }, .succeeded = false };
	}

	// ForEachCVar/ForEachCommandはConsole.hでテンプレート定義(ゼロアロケーション)。

	std::vector<String> ConsoleRegistry::GetCompletions(StringView prefix, size_t maxResults) const
	{
		const auto matches = [prefix](StringView name)
		{
			return name.StartsWithIgnoreCase(prefix);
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
