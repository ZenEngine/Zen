#include <ZnCore/Console/ConsoleVariableManager.h>

namespace zen
{
	ConsoleVariableManager& ConsoleVariableManager::Get()
	{
		// Meyersシングルトンパターン
		// 静的ローカル変数は初回アクセス時に初期化され、
		// プログラム終了時に破棄される
		static ConsoleVariableManager instance;
		return instance;
	}

	bool ConsoleVariableManager::RegisterVariable(IConsoleVariable* variable)
	{
		if (variable == nullptr)
		{
			return false;
		}

		const char* name = variable->GetName();
		if (name == nullptr || name[0] == '\0')
		{
			return false;
		}

		// 同名の変数が既に登録されているかチェック
		auto it = _variables.find(name);
		if (it != _variables.end())
		{
			// 既に登録されている場合は失敗
			return false;
		}

		_variables[name] = variable;
		return true;
	}

	IConsoleVariable* ConsoleVariableManager::FindVariable(const char* name) const
	{
		if (name == nullptr || name[0] == '\0')
		{
			return nullptr;
		}

		auto it = _variables.find(name);
		if (it != _variables.end())
		{
			return it->second;
		}

		return nullptr;
	}
}
