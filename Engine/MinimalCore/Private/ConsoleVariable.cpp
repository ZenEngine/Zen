#include <ZnMinimalCore/ConsoleVariable.h>

namespace zen
{
	ConsoleVariableRegistry& ConsoleVariableRegistry::GetInstance()
	{
		static ConsoleVariableRegistry instance;
		return instance;
	}

	void ConsoleVariableRegistry::RegisterVariable(const char8_t* name, IConsoleVariable* variable)
	{
		auto it = _variables.find(name);
		if (it != _variables.end())
		{
			// 重複登録は上書きする（警告は出さない）
			// 静的初期化の順序により、同じ変数が複数回登録される可能性がある
		}
		_variables[name] = variable;
	}

	IConsoleVariable* ConsoleVariableRegistry::FindVariable(const char8_t* name)
	{
		auto it = _variables.find(name);
		if (it != _variables.end())
		{
			return it->second;
		}
		return nullptr;
	}
}
