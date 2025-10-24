#include <ZnEngine/ObjectGlobals.h>
#include <ZnEngine/ObjectTable.h>
#include <ZnEngine/RflClass.h>
#include <memory_resource>

namespace zen
{
	namespace
	{
		Object* AllocateObject(const RflClass* rflClass)
		{
			std::pmr::memory_resource* mr{ std::pmr::get_default_resource() };
			return static_cast<Object*>(mr->allocate(rflClass->GetPropertiesSize(), rflClass->GetMinAlignment()));
		}
	}

	Object* NewObjectInternal(RflClass* rflClass, Object* templateObject)
	{
		Object* result{ AllocateObject(rflClass) };
		
		ObjectTable& objectTable = ObjectTable::GetInstance();
		objectTable.Add(result);

		return result;
	}
}