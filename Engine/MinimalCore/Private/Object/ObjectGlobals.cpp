#include <ZnMinimalCore/Object/ObjectGlobals.h>
#include <ZnMinimalCore/Object/RflClass.h>

namespace zen
{
	Object* AllocateObject(std::pmr::memory_resource& memoryResource, const RflClass* rflClass)
	{
		return static_cast<Object*>(memoryResource.allocate(rflClass->GetPropertiesSize(), rflClass->GetMinAlignment()));
	}

	void ConstructObject(Object* obj, const RflClass* rflClass)
	{
		(*rflClass->classConstructor)(ObjectInitializer{});
	}
}