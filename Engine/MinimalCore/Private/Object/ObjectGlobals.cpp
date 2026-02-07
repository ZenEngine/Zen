#include <ZnMinimalCore/Object/ObjectGlobals.h>
#include <ZnMinimalCore/Object/RflClass.h>
#include <ZnMinimalCore/Object/Object.h>
#include <cstring>

namespace zen
{
	Object* AllocateObject(std::pmr::memory_resource& memoryResource, const RflClass* rflClass)
	{
		return static_cast<Object*>(memoryResource.allocate(rflClass->GetPropertiesSize(), rflClass->GetMinAlignment()));
	}

	void ConstructObject(Object* obj, const RflClass* rflClass)
	{
		// The constructor should be called on the already allocated object
		// using placement new with the ObjectInitializer
		new (obj) Object(const_cast<RflClass*>(rflClass));
	}

	const RflField* FindProperty(const RflClass* rflClass, const char* propertyName)
	{
		if (!rflClass || !propertyName)
			return nullptr;

		RflField* current = rflClass->children;
		while (current)
		{
			if (current->name && std::strcmp(current->name, propertyName) == 0)
				return current;
			
			// Move to next field (stored in typeStruct for linked list traversal)
			current = reinterpret_cast<RflField*>(current->typeStruct);
		}

		return nullptr;
	}

	void* GetPropertyValuePtr(void* object, const RflField* field)
	{
		if (!object || !field)
			return nullptr;

		return static_cast<char*>(object) + field->offset;
	}

	const void* GetPropertyValuePtr(const void* object, const RflField* field)
	{
		if (!object || !field)
			return nullptr;

		return static_cast<const char*>(object) + field->offset;
	}
}