#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnCore/Strings/String.h>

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

		/** 衝突プリセット名(空 = カスタム。CollisionChannels.md)。 */
		[[nodiscard]] const String& CollisionPreset() const noexcept { return _collisionPreset; }
		void SetCollisionPreset(StringView preset) { _collisionPreset = String{ preset }; MarkChanged(); }
		[[nodiscard]] uint8_t ObjectChannel() const noexcept { return _objectChannel; }
		void SetObjectChannel(uint8_t channel) noexcept { _objectChannel = channel; MarkChanged(); }
		[[nodiscard]] uint64_t CollisionResponses() const noexcept { return _collisionResponses; }
		void SetCollisionResponses(uint64_t responses) noexcept { _collisionResponses = responses; MarkChanged(); }

	private:
		ZNPROPERTY() TResourcePtr<ResTerrain> _terrain{ nullptr };
		ZNPROPERTY() bool _collisionEnabled{ true };
		ZNPROPERTY() float _lodDistanceScale{ 1.0f };
		//--- 衝突チャネル(Docs/Design/CollisionChannels.md)。UE の Collision Presets / Object Type / Collision Responses と同形。
		//    preset が空でなければプロジェクト設定(WorldGameSettings::collisionPresets)のその名前を使い、下の 2 値は無視される
		//    (プリセットを直せば全配置に効く)。空 = カスタム(objectChannel + responses をそのまま使う)。
		//    responses = 32 チャネル × 2bit(0 Ignore / 1 Overlap / 2 Block)。既定 = チャネル 0(WorldStatic)・全 Block。 ---
		ZNPROPERTY() String _collisionPreset{};
		ZNPROPERTY() uint8_t _objectChannel{ 0 };
		ZNPROPERTY() uint64_t _collisionResponses{ 0xAAAAAAAAAAAAAAAAull };
	};
}
