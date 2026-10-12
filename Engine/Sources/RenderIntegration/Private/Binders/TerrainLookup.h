#pragma once
// World の「地形」(高さ / WorldData の真実)を引く共有ヘルパ(Private)。
// BiomeRuntimeBinder / FoliageScatterBinder / RiverBinder が同じ規約で使う(Docs/Design/WorldTypeIndex.md §6)。
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>

namespace zen
{
	/**
	* <see cref="FindFirstTerrain"/> の結果。
	* component == nullptr なら「有効な地形参照を持つ TerrainComponent が World に無い」(terrainId / owner / translation は既定値)。
	* component != nullptr かつ terrain == nullptr なら「参照はあるが地形がまだロード済みでない」(unresolved = true。Ready 通知で再同期する)。
	*/
	struct FirstTerrainLookup final
	{
		const TerrainComponent* component{ nullptr }; // 有効な参照を持つ最初の TerrainComponent(無ければ nullptr)
		EntityHandle owner{};                         // その owner(component != nullptr のとき有効。索引に居る間 owner は生きている)
		Guid terrainId{};                             // component が参照する地形の id(component != nullptr のとき有効)
		const ResTerrain* terrain{ nullptr };         // ロード済みの地形(参照なし / 未ロードは nullptr)
		Vector3f translation{ 0.0f, 0.0f, 0.0f };     // owner のワールド平行移動(terrain != nullptr のとき有効)
		bool unresolved{ false };                     // 参照はあるが地形が未ロード(Ready 待ち)
		// terrain を正本(ResourceManager::TryGet)から引き直したときのピン。terrain の寿命を本結果に結び付ける
		// (手元の参照が古い場合、ピン無しだと関数を抜けた時点で参照カウントが戻り、呼び手が使う間に回収され得る)。
		TResourcePtr<ResTerrain> hold{};
	};

	/**
	* World の最初の有効な地形参照を持つ TerrainComponent を引き、そのロード済み地形と owner の平行移動を返す。
	* 「最初」= World::ComponentsOf<TerrainComponent>() の順(追加順。WorldTypeIndex.md §4.5)。参照(ResourceId)が無効な
	* TerrainComponent は飛ばす。最初の有効な参照が未ロードなら、他の地形は見ずに unresolved で返す(手元の参照が古ければ
	* 正本を SelfOnly で引き直す = staleness 規則)。走査は Entity 数に依存しない。
	* 呼び手は結果を関数内で使い切る(Range は保持しない。フレームを跨ぐのは terrainId / owner だけ)。
	*/
	[[nodiscard]] inline FirstTerrainLookup FindFirstTerrain(World& world, ResourceManager& resources)
	{
		FirstTerrainLookup result{};
		for (TerrainComponent* terrainComponent : world.ComponentsOf<TerrainComponent>())
		{
			const TResourcePtr<ResTerrain>& reference{ terrainComponent->Terrain() };
			if (!reference.GetResourceId().IsValid())
			{
				continue;
			}
			result.component = terrainComponent;
			result.owner = terrainComponent->GetOwner();
			result.terrainId = reference.GetResourceId();
			const ResTerrain* terrain{ reference.Get() };
			if (terrain == nullptr || !terrain->IsLoaded())
			{
				// 正本を引き直す。ピンは結果(hold)に移して、呼び手が結果を使い切るまで terrain を生かす。
				result.hold = resources.TryGet<ResTerrain>(ResourceId{ result.terrainId }, LoadPolicy::SelfOnly);
				terrain = result.hold ? result.hold.Get() : nullptr;
				if (terrain == nullptr || !terrain->IsLoaded())
				{
					result.unresolved = true;
					return result;
				}
			}
			result.terrain = terrain;
			result.translation = ComputeWorldTransform(world, result.owner).translation;
			return result;
		}
		return result;
	}
}
