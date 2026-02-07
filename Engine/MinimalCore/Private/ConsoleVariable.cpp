#include <ZnMinimalCore/ConsoleVariable.h>

namespace zen
{
	ConsoleVariableRegistry& ConsoleVariableRegistry::GetInstance()
	{
		static ConsoleVariableRegistry instance;
		return instance;
	}

	void ConsoleVariableRegistry::RegisterVariable(const char* name, IConsoleVariable* variable)
	{
		_variables[name] = variable;
	}

	IConsoleVariable* ConsoleVariableRegistry::FindVariable(const char* name)
	{
		auto it = _variables.find(name);
		if (it != _variables.end())
		{
			return it->second;
		}
		return nullptr;
	}
}
