#pragma once
#include <ZnCore/Containers/SlotMap.h>

namespace zen
{
	class Entity;

	// Entity を指す安定ハンドル(index+version)。dod::slot_map のキー。
	// 将来のエディタ同期(instance_id)/参照にこの ID を使う。
	using EntityId = dod::slot_map_key64<Entity>;

	// Entity のレジストリ(EntityWorld が所有)。
	using EntityRegistry = dod::slot_map<Entity>;
}
