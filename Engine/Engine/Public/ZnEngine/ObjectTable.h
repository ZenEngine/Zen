#pragma once
#include <ZnMinimalCore/Containers/SlotMap.h>
#include <memory>


namespace zen
{
	class Object;

	class ObjectTable final
	{
	public:
		static ObjectTable& GetInstance();

		void Add(Object* objectToAdd);

	private:
		ObjectTable() = default;
		~ObjectTable();
		dod::slot_map64<std::unique_ptr<Object>> _objects{};
	};
}