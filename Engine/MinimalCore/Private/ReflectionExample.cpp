// Example demonstrating the reflection system usage
#include <ZnMinimalCore/Object/ObjectGlobals.h>
#include <ZnMinimalCore/Object/RflClass.h>
#include <ZnMinimalCore/Object/Object.h>
#include <iostream>

namespace zen
{
	// Example: Using the Point class reflection
	void ReflectionExample()
	{
		// Declare the Point class from Debug.cpp
		extern const RflClass* GetPointClass();
		
		const RflClass* pointClass = GetPointClass();
		
		std::cout << "Point class metadata:\n";
		std::cout << "  Size: " << pointClass->GetPropertiesSize() << " bytes\n";
		std::cout << "  Alignment: " << pointClass->GetMinAlignment() << " bytes\n";
		
		// Iterate through properties
		std::cout << "\nProperties:\n";
		RflField* field = pointClass->children;
		int propertyIndex = 0;
		while (field)
		{
			std::cout << "  [" << propertyIndex << "] " << field->name 
					  << " (offset: " << field->offset 
					  << ", size: " << field->size << ")\n";
			
			// Navigate to next field using typeStruct as linked list pointer
			field = reinterpret_cast<RflField*>(field->typeStruct);
			propertyIndex++;
		}
		
		// Test property lookup by name
		const RflField* xField = FindProperty(pointClass, "x");
		if (xField)
		{
			std::cout << "\nFound property 'x' at offset " << xField->offset << "\n";
		}
		
		const RflField* yField = FindProperty(pointClass, "y");
		if (yField)
		{
			std::cout << "Found property 'y' at offset " << yField->offset << "\n";
		}
		
		const RflField* zField = FindProperty(pointClass, "z");
		if (zField)
		{
			std::cout << "Found property 'z' at offset " << zField->offset << "\n";
		}
	}
}

// Note: This file demonstrates how to use the reflection system.
// In a real application, you would call ReflectionExample() from your main function.
