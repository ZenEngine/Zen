#pragma once
#include <ZnCore/Containers/SlotMap.h>

namespace zen
{
	class Entity;

	// Entity を指す**実行時ハンドル**(index+version)。dod::slot_map のキー。
	// **保存してはならない** — 値は World のセッション内でのみ意味を持ち、version で stale 化し、
	// cook 境界を跨ぐと別の番号空間になる(cooked payload の id は prefab-local で、
	// PrefabInstantiator が spawn 時に local→EntityHandle へ写像する)。
	// 永続する参照が必要な場合は、authoring 側の id を持つ別の型を使う。
	using EntityHandle = dod::slot_map_key64<Entity>;

	// Entity のレジストリ(World が所有)。
	using EntityRegistry = dod::slot_map<Entity>;
}
