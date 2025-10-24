#pragma once

namespace zen
{
	class Object;
	class RflClass;

	Object* NewObjectInternal(RflClass* rflClass, Object* templateObject);

	template<typename T>
	T* NewObject(RflClass* rflClass, Object* templateObject = nullptr)
	{
		return static_cast<T*>(NewObjectInternal(rflClass, templateObject));
	}
}