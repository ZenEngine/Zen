#pragma once
#include <ZnMinimalCore/CoreTypes.h>

namespace zen
{
	struct ObjectInitializer
	{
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

		uint32_t propertiesSize{};
		uint32_t minAlignment{};
	};

	class RflClass : public RflStruct
	{
	public:
		using ClassConstructorType = void (*)(const ObjectInitializer&);
	};
}