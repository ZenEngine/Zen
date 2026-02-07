#include <source_location>
#include <ZnMinimalCore/Object/ObjectGlobals.h>
#include <ZnMinimalCore/Object/RflClass.h>

namespace zen
{
	struct Point
	{
		float x;
		float y;
		float z;
	};

	RflClass const* GetPointClass()
	{
		static RflField xField;
		static RflField yField;
		static RflField zField;
		static RflClass pointClass;
		static bool initialized = false;

		if (!initialized)
		{
			// Initialize x field
			xField.name = "x";
			xField.offset = offsetof(Point, x);
			xField.size = sizeof(Point::x);
			xField.typeStruct = nullptr;

			// Initialize y field
			yField.name = "y";
			yField.offset = offsetof(Point, y);
			yField.size = sizeof(Point::y);
			yField.typeStruct = nullptr;

			// Initialize z field
			zField.name = "z";
			zField.offset = offsetof(Point, z);
			zField.size = sizeof(Point::z);
			zField.typeStruct = nullptr;

			// Link fields together using typeStruct as a linked list pointer
			// Note: typeStruct serves dual purpose here - linking fields in a list
			// and potentially holding type information for complex types
			xField.typeStruct = reinterpret_cast<RflStruct*>(&yField);
			yField.typeStruct = reinterpret_cast<RflStruct*>(&zField);

			// Initialize class
			pointClass.children = &xField;
			pointClass.propertiesSize = sizeof(Point);
			pointClass.minAlignment = alignof(Point);
			pointClass.classFlags = ClassFlags::None;
			pointClass.classConstructor = [](const ObjectInitializer& init) {};

			initialized = true;
		}

		return &pointClass;
	}
}