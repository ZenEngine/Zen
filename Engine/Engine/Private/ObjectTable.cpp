#include <ZnEngine/ObjectTable.h>
#include <ZnEngine/Object.h>

namespace zen
{
	ObjectTable::~ObjectTable()
	{
	}

	ObjectTable& ObjectTable::GetInstance()
	{
		static ObjectTable instance{};
		return instance;
	}

	void ObjectTable::Add(Object* objectToAdd)
	{
		dod::slot_map_key64<std::unique_ptr<Object>> key{ _objects.emplace(std::unique_ptr<Object>(objectToAdd)) };
		objectToAdd->_handle = key;
	}
}