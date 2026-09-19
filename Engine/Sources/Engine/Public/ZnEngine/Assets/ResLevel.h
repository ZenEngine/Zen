#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResPrefab.h>

namespace zen
{
	/**
	* レベル資産(Resource 層・**純 CPU データ**)。エディタの LevelAsset は PrefabAsset と同じ EntityAsset
	* なので、cook 産物も Prefab と同じ `PrefabProduct`(ネストと上書きを解決済みのフラットなエンティティ列)。
	* ランタイムから見た違いは wire 型 ID(LevelAsset の型 ID)と実体化の仕方(親なし・複数ルート・
	* トランスフォームは cooked の値のまま = `SpawnLevel`)だけで、product の復号は ResPrefab と共通。
	*
	* スタンドアロン起動(`Zen-Entry --level=<identity>`)の入口。エディタ経路のレベルは SceneSync で
	* エンティティ単位に流れてくるのでこの型を通らない。
	*/
	class ResLevel final : public ResPrefab
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Level");
	};
}
