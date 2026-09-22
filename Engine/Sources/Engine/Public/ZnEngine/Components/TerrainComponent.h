#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResTerrain.h>

namespace zen
{
	/**
	* 地形(heightmap quadtree)コンポーネント。1 entity = 1 TerrainAsset。entity の TransformComponent が
	* 地形原点の配置(平行移動のみ想定。回転/スケールは MVP では無視される)。
	* 描画は RenderSceneBinder → TerrainFeature(ノード=通常の meshlet インスタンス)、物理は
	* WorldPhysicsAttachment → Jolt HeightFieldShape(セクタ = 1 Body)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Landscape/Terrain") // 1 Entity = 1 地形
	class ZNENGINE_API TerrainComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const TResourcePtr<ResTerrain>& Terrain() const noexcept { return _terrain; }
		void SetTerrain(TResourcePtr<ResTerrain> terrain) noexcept { _terrain = terrain; MarkChanged(); }

		[[nodiscard]] bool IsCollisionEnabled() const noexcept { return _collisionEnabled; }
		void SetCollisionEnabled(bool enabled) noexcept { _collisionEnabled = enabled; MarkChanged(); }

		/** LOD 距離倍率(1 = 既定。大きいほど遠くまで細かい段を使う=分割距離 = ノード辺長 × 倍率)。 */
		[[nodiscard]] float LodDistanceScale() const noexcept { return _lodDistanceScale; }
		void SetLodDistanceScale(float scale) noexcept { _lodDistanceScale = scale; MarkChanged(); }

	private:
		ZNPROPERTY() TResourcePtr<ResTerrain> _terrain{ nullptr };
		ZNPROPERTY() bool _collisionEnabled{ true };
		ZNPROPERTY() float _lodDistanceScale{ 1.0f };
	};
}
