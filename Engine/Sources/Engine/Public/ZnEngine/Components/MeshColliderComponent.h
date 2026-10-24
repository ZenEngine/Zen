#pragma once
#include "ColliderComponent.h"
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResStaticMesh.h> // TResourcePtr<ResStaticMesh> は kTypeId/基底に完全型が要る
#include <ZnMeshCook/CollisionPolicy.h>    // MeshCollisionRequest(同番号)

namespace zen
{
	/**
	* メッシュ由来コリジョンの使い方(Collision.md §3-4)。値は MeshCollisionRequest と同番号(wire 凍結)。
	*  - AssetDefault : 形状ソースのメッシュアセットが持つ既定方針(CollisionDefault)に従う
	*  - None         : 当てない(Prefab インスタンスで基底のコライダーを無効化する手段でもある)
	*  - Simple       : 凸包(動的ボディ可)
	*  - Complex      : トライメッシュ(Static 限定)
	*/
	ZNENUM()
	enum class MeshCollisionMode : uint8_t
	{
		AssetDefault = 0,
		None = 1,
		Simple = 2,
		Complex = 3,
	};

	[[nodiscard]] constexpr MeshCollisionRequest ToMeshCollisionRequest(MeshCollisionMode mode) noexcept
	{
		switch (mode)
		{
		case MeshCollisionMode::None:    return MeshCollisionRequest::None;
		case MeshCollisionMode::Simple:  return MeshCollisionRequest::Simple;
		case MeshCollisionMode::Complex: return MeshCollisionRequest::Complex;
		case MeshCollisionMode::AssetDefault:
		default: return MeshCollisionRequest::AssetDefault;
		}
	}

	/**
	* メッシュアセットの形状(凸包/トライメッシュ)で当てるコライダー(Collision.md D4/D5)。
	* **衝突は明示コライダーがあるときだけ**存在する: StaticMeshComponent 単独のエンティティは当たらない
	* (旧 StaticMeshComponent::_collisionEnabled の後継。配置時に spawner が Transform+StaticMesh+これを 1 アクションで置く)。
	*
	*  - 形状データはアセットの中(独立コリジョンアセット型は無い)。_shapeSource が無効なら同エンティティの
	*    StaticMeshComponent のメッシュを使う。別メッシュを指せば「見た目は高密度、当たりは粗い別メッシュ」が組める。
	*  - _mode = AssetDefault はアセットの既定方針への**参照**(値のスナップショットではない = アセットの一括変更に追従)。
	*  - 同エンティティの他の ColliderComponent 派生(Box/Sphere/Capsule)と 1 ボディの複合形状になる(§3-5)。
	*  - 結線は WorldPhysicsAttachment、ボディ無しクエリは WorldQueryAttachment(描画側はこれを知らない)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Physics/Mesh Collider")
	class ZNENGINE_API MeshColliderComponent : public ColliderComponent
	{
		ZEN_REFLECT_BODY()
	public:
		/** 形状ソース(無効 = 同エンティティの StaticMeshComponent のメッシュ)。結線層が lazy 解決の結果を書き戻すため可変参照も公開。 */
		[[nodiscard]] const TResourcePtr<ResStaticMesh>& ShapeSource() const noexcept { return _shapeSource; }
		[[nodiscard]] TResourcePtr<ResStaticMesh>& ShapeSource() noexcept { return _shapeSource; }
		void SetShapeSource(TResourcePtr<ResStaticMesh> mesh) noexcept { _shapeSource = std::move(mesh); MarkChanged(); }

		[[nodiscard]] MeshCollisionMode Mode() const noexcept { return _mode; }
		void SetMode(MeshCollisionMode mode) noexcept { _mode = mode; MarkChanged(); }
		[[nodiscard]] MeshCollisionRequest Request() const noexcept { return ToMeshCollisionRequest(_mode); }

	private:
		// 形状の出どころ。無効 = 同エンティティの描画メッシュ(StaticMeshComponent)。
		ZNPROPERTY()
		TResourcePtr<ResStaticMesh> _shapeSource{};

		// 使い方(既定 = アセットの既定方針に従う)。
		ZNPROPERTY()
		MeshCollisionMode _mode{ MeshCollisionMode::AssetDefault };
	};
}
