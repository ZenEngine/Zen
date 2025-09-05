#pragma once
#include <cstdint>

namespace zen
{
	struct ObjectInitializer
	{

	};

	enum class ClassFlags
	{
		None = 0u,
	};

	class RflField
	{
	public:
		RflField() = default;
	};


	class RflStruct
	{
	public:
		uint32_t GetPropertiesSize() const
		{
			return propertiesSize;
		}

		uint32_t GetMinAlignment() const
		{
			return minAlignment;
		}

		RflField* children{};
		uint32_t propertiesSize{};
		uint32_t minAlignment{};
	};

	class RflClass : public RflStruct
	{
	public:
		using ClassConstructorType = void (*)(const ObjectInitializer&);

		bool HasAnyClassFlags(ClassFlags flagsToCheck) const
		{
			return false;
		}

		ClassConstructorType classConstructor;
	};
}