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

	// Forward declaration
	class RflStruct;

	class RflField
	{
	public:
		RflField() = default;
		
		const char* GetName() const { return name; }
		uint32_t GetOffset() const { return offset; }
		uint32_t GetSize() const { return size; }
		
		const char* name{};
		uint32_t offset{};
		uint32_t size{};
		RflStruct* typeStruct{};  // Type information for complex types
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
			return (static_cast<uint32_t>(classFlags) & static_cast<uint32_t>(flagsToCheck)) != 0;
		}

		ClassConstructorType classConstructor;
		ClassFlags classFlags{ ClassFlags::None };
	};
}