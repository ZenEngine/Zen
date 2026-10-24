#pragma once
#include <ZnNavigationIntegration/NavigationIntegrationApi.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Vector3.h>

#include <cstdint>

namespace zen
{
	/**
	* ナビメッシュを作る範囲(Docs/Design/Navigation.md §5)。エンティティの位置を中心とする軸平行の箱
	* (半径 = halfExtents × |拡縮|。回転は掛けない)。World に 1 つでもあれば、ナビは箱の中だけに作る。
	* 1 つも無ければ、形のある所全部に作る。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Navigation/Nav Mesh Bounds")
	class ZNNAVIGATIONINTEGRATION_API NavMeshBoundsComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const Vector3f& HalfExtents() const noexcept { return _halfExtents; }
		void SetHalfExtents(const Vector3f& halfExtents) noexcept { _halfExtents = halfExtents; MarkChanged(); }

	private:
		ZNPROPERTY()
		Vector3f _halfExtents{ 10.0f, 5.0f, 10.0f };
	};

	/**
	* エンティティのナビへの関わり方(Docs/Design/Navigation.md §5・§6)。
	* - ignoreFromBuild = true: そのエンティティの形(コライダー・地形)をナビメッシュに入れない(通り抜けられる飾りなど)。
	* - ignoreFromBuild = false かつ area ≠ 0: 形は入れ、その形の上の歩ける面をエリア area(1..62)で塗る
	*   (歩く人の種類ごとの通りにくさで避けさせる = 泥・水たまり・危険地帯)。
	*/
	ZNCLASS(DisallowMultiple, AddComponentMenu = "Navigation/Nav Modifier")
	class ZNNAVIGATIONINTEGRATION_API NavModifierComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] bool IgnoreFromBuild() const noexcept { return _ignoreFromBuild; }
		void SetIgnoreFromBuild(bool ignore) noexcept { _ignoreFromBuild = ignore; MarkChanged(); }
		[[nodiscard]] uint8_t Area() const noexcept { return _area; }
		void SetArea(uint8_t area) noexcept { _area = area; MarkChanged(); }

	private:
		ZNPROPERTY()
		bool _ignoreFromBuild{ true };

		/** 塗るエリア(0 = 塗らない。1..62 = ゲームが決める。63 = 既定の歩ける面)。 */
		ZNPROPERTY()
		uint8_t _area{ 0 };
	};

	/**
	* 歩ける面どうしをつなぐリンク(ジャンプ・飛び降り・はしご。Docs/Design/Navigation.md §6)。
	* 始点・終点はエンティティのローカル座標(変換を掛けてワールドへ)。bidirectional = false は始点 → 終点の一方通行。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Navigation/Nav Link")
	class ZNNAVIGATIONINTEGRATION_API NavLinkComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const Vector3f& StartOffset() const noexcept { return _startOffset; }
		void SetStartOffset(const Vector3f& offset) noexcept { _startOffset = offset; MarkChanged(); }
		[[nodiscard]] const Vector3f& EndOffset() const noexcept { return _endOffset; }
		void SetEndOffset(const Vector3f& offset) noexcept { _endOffset = offset; MarkChanged(); }
		[[nodiscard]] float Radius() const noexcept { return _radius; }
		void SetRadius(float radius) noexcept { _radius = radius; MarkChanged(); }
		[[nodiscard]] bool Bidirectional() const noexcept { return _bidirectional; }
		void SetBidirectional(bool bidirectional) noexcept { _bidirectional = bidirectional; MarkChanged(); }

	private:
		ZNPROPERTY()
		Vector3f _startOffset{ 0.0f, 0.0f, 0.0f };

		ZNPROPERTY()
		Vector3f _endOffset{ 0.0f, 0.0f, 2.0f };

		/** 始点・終点を歩ける面へ結ぶ探索半径(m)。 */
		ZNPROPERTY()
		float _radius{ 0.5f };

		ZNPROPERTY()
		bool _bidirectional{ true };
	};

	/**
	* 障害物(Docs/Design/Navigation.md §6)。エンティティの位置を中心とする箱(半径 = halfExtents × |拡縮|。回転は外接する
	* 軸平行の箱で近似)の中の歩ける面を削る。動くと、前後の位置にかかるタイルだけを作り直す(別スレッド)。
	* コライダー・RigidBody とは独立(動く物の形はナビに入らないので、通せんぼさせたい物にはこれを付ける)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, DisallowMultiple, AddComponentMenu = "Navigation/Nav Obstacle")
	class ZNNAVIGATIONINTEGRATION_API NavObstacleComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] const Vector3f& HalfExtents() const noexcept { return _halfExtents; }
		void SetHalfExtents(const Vector3f& halfExtents) noexcept { _halfExtents = halfExtents; MarkChanged(); }

	private:
		ZNPROPERTY()
		Vector3f _halfExtents{ 0.5f, 1.0f, 0.5f };
	};
}
