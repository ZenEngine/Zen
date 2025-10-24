#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <ZnMinimalCore/Containers/SlotMap.h>
#include <memory>

namespace zen
{
	class Object;
	class RflClass;
	enum class ObjectFlags : int32_t
	{
		None = 0x00,
		PendingDestory = 0x01,
	};


	class ObjectHandleBase
	{
	public:
		explicit ObjectHandleBase(dod::slot_map_key64<std::unique_ptr<Object>> handle)
			: _handle{ handle }
		{
		}

		bool IsValid() const { return true; }
		//Object* Get();

	private:
		dod::slot_map_key64<std::unique_ptr<Object>> _handle{};
	};

	template<typename T>
	class TObjectHandle : public ObjectHandleBase
	{
	public:

	};

	class Object
	{
		friend class ObjectTable;
	public:
		virtual ~Object() = default;

		bool IsPendingKill() const { return false; }
		void MarkPendingKill() {}

	private:
		ObjectFlags _objectFlags{ ObjectFlags::None };
		dod::slot_map_key64<std::unique_ptr<Object>> _handle{};
	};
}