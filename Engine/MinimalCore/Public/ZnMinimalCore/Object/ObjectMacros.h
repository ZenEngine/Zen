#pragma once
#include <cstdint>

namespace zen
{
    class RflClass;

	enum class PropertyFlags : uint64_t
	{
		None = 0u,
		Deprecated = 0x0000000020000000, ///< 非推奨プロパティ
	};
}

#define ZEN_GENERATED_BODY(...)

#define DETAIL_ZEN_DECLARE_CLASS() \
public: \
	inline static zen::RflClass* StaticClass(); \
private:

// Helper macro to define StaticClass implementation
// Note: classConstructor is set to an empty lambda for now. It's reserved for future use
// when we need custom construction logic for derived classes. Currently, ConstructObject()
// uses direct placement new to construct Object instances.
#define DETAIL_ZEN_IMPLEMENT_CLASS(ClassName, BaseClass) \
zen::RflClass* ClassName::StaticClass() \
{ \
	static zen::RflClass classInfo; \
	static bool initialized = false; \
	if (!initialized) \
	{ \
		classInfo.propertiesSize = sizeof(ClassName); \
		classInfo.minAlignment = alignof(ClassName); \
		classInfo.classFlags = zen::ClassFlags::None; \
		classInfo.classConstructor = [](const zen::ObjectInitializer& init) {}; \
		initialized = true; \
	} \
	return &classInfo; \
}
