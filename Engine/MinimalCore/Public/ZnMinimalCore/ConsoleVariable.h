#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <ZnMinimalCore/Platform.h>
#include <string>
#include <unordered_map>
#include <memory>
#include <variant>
#include <optional>
#include <functional>

namespace zen
{
	enum class ConsoleVariableType
	{
		Int,
		Float,
		Bool,
		String,
		Command
	};

	class IConsoleVariable
	{
	public:
		virtual ~IConsoleVariable() = default;
		virtual const char8_t* GetName() const = 0;
		virtual const char8_t* GetHelp() const = 0;
		virtual ConsoleVariableType GetType() const = 0;

		// 型安全なアクセスメソッド（デフォルト実装はnulloptを返す）
		virtual std::optional<int32_t> GetInt() const { return std::nullopt; }
		virtual std::optional<float> GetFloat() const { return std::nullopt; }
		virtual std::optional<bool> GetBool() const { return std::nullopt; }

		virtual void SetInt(int32_t value) {}
		virtual void SetFloat(float value) {}
		virtual void SetBool(bool value) {}
	};

	template<typename T>
	class ConsoleVariable : public IConsoleVariable
	{
	public:
		ConsoleVariable(const char8_t* name, T defaultValue, const char8_t* help)
			: _name(name)
			, _value(defaultValue)
			, _help(help)
		{
		}

		const char8_t* GetName() const override { return _name.c_str(); }
		const char8_t* GetHelp() const override { return _help.c_str(); }
		
		ConsoleVariableType GetType() const override
		{
			if constexpr (std::is_same_v<T, int32_t>)
			{
				return ConsoleVariableType::Int;
			}
			else if constexpr (std::is_same_v<T, float>)
			{
				return ConsoleVariableType::Float;
			}
			else if constexpr (std::is_same_v<T, bool>)
			{
				return ConsoleVariableType::Bool;
			}
			else
			{
				return ConsoleVariableType::String;
			}
		}

		// 型に応じたGet/Setメソッドのオーバーライド
		std::optional<int32_t> GetInt() const override
		{
			if constexpr (std::is_same_v<T, int32_t>)
			{
				return _value;
			}
			return std::nullopt;
		}

		std::optional<float> GetFloat() const override
		{
			if constexpr (std::is_same_v<T, float>)
			{
				return _value;
			}
			return std::nullopt;
		}

		std::optional<bool> GetBool() const override
		{
			if constexpr (std::is_same_v<T, bool>)
			{
				return _value;
			}
			return std::nullopt;
		}

		void SetInt(int32_t value) override
		{
			if constexpr (std::is_same_v<T, int32_t>)
			{
				_value = value;
			}
		}

		void SetFloat(float value) override
		{
			if constexpr (std::is_same_v<T, float>)
			{
				_value = value;
			}
		}

		void SetBool(bool value) override
		{
			if constexpr (std::is_same_v<T, bool>)
			{
				_value = value;
			}
		}

		T GetValue() const { return _value; }
		void SetValue(T value) { _value = value; }

	private:
		std::u8string _name;
		T _value;
		std::u8string _help;
	};

	class ConsoleVariableRegistry
	{
	public:
		static ConsoleVariableRegistry& GetInstance();

		void RegisterVariable(const char8_t* name, IConsoleVariable* variable);
		IConsoleVariable* FindVariable(const char8_t* name);

		const std::unordered_map<std::u8string, IConsoleVariable*>& GetAllVariables() const
		{
			return _variables;
		}

	private:
		ConsoleVariableRegistry() = default;
		~ConsoleVariableRegistry() = default;
		ConsoleVariableRegistry(const ConsoleVariableRegistry&) = delete;
		ConsoleVariableRegistry& operator=(const ConsoleVariableRegistry&) = delete;

		std::unordered_map<std::u8string, IConsoleVariable*> _variables;
	};

	// コンソールコマンドのインターフェース
	class IConsoleCommand : public IConsoleVariable
	{
	public:
		virtual void Execute() = 0;
	};

	// 関数を実行するコンソールコマンド
	class ConsoleCommand : public IConsoleCommand
	{
	public:
		using CommandFunction = std::function<void()>;

		ConsoleCommand(const char8_t* name, CommandFunction func, const char8_t* help)
			: _name(name)
			, _function(std::move(func))
			, _help(help)
		{
		}

		const char8_t* GetName() const override { return _name.c_str(); }
		const char8_t* GetHelp() const override { return _help.c_str(); }
		ConsoleVariableType GetType() const override { return ConsoleVariableType::Command; }

		void Execute() override
		{
			if (_function)
			{
				_function();
			}
		}

	private:
		std::u8string _name;
		CommandFunction _function;
		std::u8string _help;
	};

	// 自動登録コンソール変数
	// UEのFAutoConsoleVariableに似た機能
	// 静的変数として宣言することで、プログラム起動時に自動的に登録される
	// 
	// リンカー最適化について:
	// コンストラクタでレジストリに登録する副作用があるため、
	// コンパイラ属性なしでもリンカーによって削除されません。
	// これはUnreal Engineと同じアプローチです。
	template<typename T>
	class AutoConsoleVariable
	{
	public:
		AutoConsoleVariable(const char8_t* name, T defaultValue, const char8_t* help)
			: _variable(name, defaultValue, help)
		{
			// コンストラクタでレジストリに登録
			// これにより、静的変数が初期化される際に自動的に登録される
			ConsoleVariableRegistry::GetInstance().RegisterVariable(name, &_variable);
		}

		T GetValue() const { return _variable.GetValue(); }
		void SetValue(T value) { _variable.SetValue(value); }

		operator T() const { return GetValue(); }
		AutoConsoleVariable& operator=(T value)
		{
			SetValue(value);
			return *this;
		}

	private:
		ConsoleVariable<T> _variable;
	};

	// 自動登録コンソールコマンド
	// AutoConsoleVariableと同様に、静的変数として宣言することで自動的に登録される
	class AutoConsoleCommand
	{
	public:
		using CommandFunction = std::function<void()>;

		AutoConsoleCommand(const char8_t* name, CommandFunction func, const char8_t* help)
			: _command(name, std::move(func), help)
		{
			// コンストラクタでレジストリに登録
			ConsoleVariableRegistry::GetInstance().RegisterVariable(name, &_command);
		}

		void Execute() { _command.Execute(); }

	private:
		ConsoleCommand _command;
	};
}
