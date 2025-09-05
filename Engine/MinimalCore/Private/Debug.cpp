#include <source_location>
#include <ZnMinimalCore/Object/ObjectGlobals.h>

namespace zen
{
	struct Point
	{

	};

	RflClass const* GetClassImpl()
	{
		static GenericPropertyInfo newProp{};
		static detail::TClassStorage<Point, 3> reflected([](auto self) 
			{
				self->properties[0] = reinterpret_cast<PropertyInfoBase*>(&newProp);
			});

		return nullptr;
	}
}