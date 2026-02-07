#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <ZnMinimalCore/Platform.h>
#include <string>
#include <unordered_map>
#include <memory>
#include <variant>

namespace zen
{
	enum class ConsoleVariableType
	{
		Int,
		Float,
		Bool,
		String
	};

	class IConsoleVariable
	{
	public:
		virtual ~IConsoleVariable() = default;
		virtual const char* GetName() const = 0;
		virtual const char* GetHelp() const = 0;
		virtual ConsoleVariableType GetType() const = 0;
	};

	template<typename T>
	class ConsoleVariable : public IConsoleVariable
	{
	public:
		ConsoleVariable(const char* name, T defaultValue, const char* help)
			: _name(name)
			, _value(defaultValue)
			, _help(help)
		{
		}

		const char* GetName() const override { return _name.c_str(); }
		const char* GetHelp() const override { return _help.c_str(); }
		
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

		T GetValue() const { return _value; }
		void SetValue(T value) { _value = value; }

	private:
		std::string _name;
		T _value;
		std::string _help;
	};

	class ConsoleVariableRegistry
	{
	public:
		static ConsoleVariableRegistry& GetInstance();

		void RegisterVariable(const char* name, IConsoleVariable* variable);
		IConsoleVariable* FindVariable(const char* name);

		template<typename T>
		ConsoleVariable<T>* FindVariableTyped(const char* name)
		{
			auto* var = FindVariable(name);
			if (var == nullptr)
			{
				return nullptr;
			}
			return dynamic_cast<ConsoleVariable<T>*>(var);
		}

		const std::unordered_map<std::string, IConsoleVariable*>& GetAllVariables() const
		{
			return _variables;
		}

	private:
		ConsoleVariableRegistry() = default;
		~ConsoleVariableRegistry() = default;
		ConsoleVariableRegistry(const ConsoleVariableRegistry&) = delete;
		ConsoleVariableRegistry& operator=(const ConsoleVariableRegistry&) = delete;

		std::unordered_map<std::string, IConsoleVariable*> _variables;
	};

	// リンカー最適化を回避するための属性
#if defined(ZEN_COMPILER_MSVC)
	// MSVCでは#pragma section + __declspec(allocate)を使用して
	// 特別なセクションに配置することでリンカー削除を防ぐ
	#pragma section(".cvar$a", read)
	#define ZEN_CONSOLE_VARIABLE_USED __declspec(allocate(".cvar$a"))
#elif defined(ZEN_COMPILER_CLANG) || defined(ZEN_COMPILER_GCC)
	#define ZEN_CONSOLE_VARIABLE_USED __attribute__((used))
#else
	#define ZEN_CONSOLE_VARIABLE_USED
#endif

	// 自動登録コンソール変数
	// UEのFAutoConsoleVariableに似た機能
	// 静的変数として宣言することで、プログラム起動時に自動的に登録される
	template<typename T>
	class AutoConsoleVariable
	{
	public:
		AutoConsoleVariable(const char* name, T defaultValue, const char* help)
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
}
