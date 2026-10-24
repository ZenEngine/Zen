#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	// 型レジストリのシングルトン。DLL境界をまたいでも単一インスタンスになるよう、ここ(Core.dll)で実体を持つ。
	TypeRegistry& TypeRegistry::Get()
	{
		static TypeRegistry s_instance{};
		return s_instance;
	}
}
