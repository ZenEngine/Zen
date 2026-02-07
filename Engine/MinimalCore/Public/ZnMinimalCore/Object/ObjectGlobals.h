#pragma once
#include <memory_resource>
#include <cstdint>
#include <cstddef>

namespace zen
{
	class RflClass;
	class RflField;
	class Object;

	using SetterFuncPtr = void(*)(void* container, const void* value);
	using GetterFuncPtr = void(*)(const void* container, void* outValue);

	struct PropertyInfoBase final
	{
		const char8_t* name;
	};

	struct GenericPropertyInfo final
	{
		const char8_t* name;
		uint16_t offsetInBytes;
		int32_t elementSizeInBytes;
		SetterFuncPtr setterFunc;
		GetterFuncPtr getterFunc;
	};
	static_assert((offsetof(PropertyInfoBase, name) == offsetof(GenericPropertyInfo, name)));
	static_assert(sizeof(PropertyInfoBase::name) == sizeof(GenericPropertyInfo::name));

	using FloatPropertyInfo = GenericPropertyInfo;

	namespace detail
	{
		template<typename T, std::size_t NProperties>
		struct TClassStorage final
		{
			template<typename Lambda>
			TClassStorage(Lambda&& ctor) noexcept
			{
				ctor(this);
			}

			PropertyInfoBase* properties[NProperties]{};
			uint32_t classFlags{};
		};

		template<typename T>
		struct TClassStorage<T, 0> final
		{
			uint32_t classFlags;
		};
	}

	Object* AllocateObject(std::pmr::memory_resource& memoryResource, const RflClass* rflClass);
	void ConstructObject(Object* obj, const RflClass* rflClass);

	// Property access utilities
	const RflField* FindProperty(const RflClass* rflClass, const char* propertyName);
	void* GetPropertyValuePtr(void* object, const RflField* field);
	const void* GetPropertyValuePtr(const void* object, const RflField* field);

	template<typename T>
	T* NewObject(std::pmr::memory_resource& memoryResource, const RflClass* rflClass = T::StaticClass())
	{
		Object* obj = AllocateObject(memoryResource, rflClass);
		ConstructObject(obj, rflClass);
		return static_cast<T*>(obj);
	}
}