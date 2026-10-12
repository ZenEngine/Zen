#pragma once
#include <ZnPhysicsIntegration/PhysicsIntegrationApi.h>
#include <ZnPhysicsIntegration/PhysicsShapeCache.h>
#include <ZnPhysics/PhysicsQueryScene.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class Entity;
	class World;
	class TaskSystem;
	class WorldPhysicsAttachment;

	/**
	* World に添付する**ボディ無しの空間クエリ**(Collision.md D7 の「編集中はボディを作らない」を守ったまま、
	* 床スナップ・配置・静的レイキャストに答える層)。
	*
	* 役割:
	*  - World のコリジョン源(ColliderComponent 派生 = Box/Sphere/Capsule/MeshCollider / TerrainComponent)を
	*    <see cref="PhysicsQueryScene"/> のインスタンスへ写す。ボディ・ソルバー・島は持たない。
	*    StaticMeshComponent 単独は対象外(Collision.md D4: 明示コライダーがあるときだけ当たる)。
	*  - 形状は WorldPhysicsAttachment の形状登録簿(PhysicsWorld)を**共有**する(D6 の共有形状と同じ実体。
	*    メッシュは専用の PhysicsShapeCache で参照カウント。地形/プリミティブは本添付物が所有)。
	*  - 同期は**遅延**: クエリ(CastRay/CastBox/Refresh)の直前に、World の型索引から形状源を持つ entity
	*    (`ComponentsOf<ColliderComponent>()` ∪ `ComponentsOf<TerrainComponent>()` の owner を dedupe。
	*    Docs/Design/WorldTypeIndex.md §6)を集め、追加/姿勢変更/表示状態/削除を反映する。費用は形状源を持つ
	*    entity 数(signature と WorldTransform の計算)に比例し、World 全体の entity 数には依存しない。
	*    編集操作(キー 1 回)向けで、高頻度化する段階で World の変更リストによる差分更新へ置き換える(API 不変)。
	*  - 追加/変更は observer ではなく上の候補走査で拾う(エディタ world も今は NotifyEntityReady を発火するが、
	*    遅延走査は編集操作の姿勢/表示状態の追従を兼ねるので据え置き)。削除だけは observer で即時に外す。
	*
	* レイヤ: kLayerVisible = 階層的に表示中 / kLayerHidden = 非表示(Visible=false か EditorHidden)。
	* エディタ操作は Visible のみ、ゲームプレイ側は必要に応じて両方を対象にする。
	*/
	class ZNPHYSICSINTEGRATION_API WorldQueryAttachment final : public WorldSubsystem, public WorldObserver
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)

	public:
		static constexpr uint32_t kLayerVisible{ 1u << 0 };
		static constexpr uint32_t kLayerHidden{ 1u << 1 };

		/** tasks = メッシュ形状のワーカー構築(null なら同期構築。編集操作は結果を即座に使うので同期が既定)。 */
		explicit WorldQueryAttachment(World& world, TaskSystem* tasks = nullptr);
		~WorldQueryAttachment() override;

		WorldQueryAttachment(const WorldQueryAttachment&) = delete;
		WorldQueryAttachment& operator=(const WorldQueryAttachment&) = delete;

		void DeclareDependencies(WorldSubsystemDependencyBuilder& builder) const override;
		void Initialize(WorldSubsystemCollection& collection) override;
		void Deinitialize() override;

		/** World の現状をクエリシーンへ同期する(クエリ関数は内部で呼ぶ。Scene() を直接使う前に呼ぶこと)。 */
		void Refresh();

		/** レイキャスト(最近傍)。呼ぶ前に Refresh する。 */
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			const PhysicsQueryFilter& filter, PhysicsQueryHit& outHit);
		/** 箱スイープ(最近傍)。呼ぶ前に Refresh する。 */
		[[nodiscard]] bool CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
			const Vector3f& direction, float maxDistance, const PhysicsQueryFilter& filter, PhysicsQueryHit& outHit);

		/** 同期済みのクエリシーン(複数回問い合わせる呼び出し側向け。Refresh() 後に使う)。未初期化なら null。 */
		[[nodiscard]] const PhysicsQueryScene* Scene() const noexcept { return _scene.get(); }

		[[nodiscard]] size_t BindingCount() const noexcept { return _bindings.size(); }
		/** 形状構築待ち(ワーカー構築時)の entity 数。同期構築なら常に 0。 */
		[[nodiscard]] size_t PendingCount() const noexcept { return _pendingCount; }

		// WorldObserver(削除は即時に外す。追加/変更は Refresh の候補走査で拾う)
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;

	private:
		struct Binding final
		{
			std::vector<PhysicsQueryInstanceId> instances{};
			std::vector<PhysicsShapeId> ownedShapes{}; // 地形セクタ/プリミティブ(本添付物が所有)
			std::vector<PhysicsShapeKey> shapeKeys{};  // メッシュ(PhysicsShapeCache の参照カウント。複数 MeshCollider 可)
			uint64_t signature{ 0 };  // 形状の出どころ(コンポーネント値/アセット世代/スケール)。変化=作り直し
			WorldTransform lastWorld{};
			uint32_t layers{ 0 };
			bool pending{ false };    // 形状構築待ち(次の Refresh で再試行)
			bool failed{ false };     // 構築失敗(signature が変わるまで再試行しない)
			bool seen{ false };       // 走査マーク
		};

		void Unbind(uint64_t entityRaw);
		void ReleaseBinding(Binding& binding);
		/** entity の形状を(再)構築してインスタンスを積む。構築待ちなら pending=true で戻る。 */
		void Bind(Entity& entity, EntityHandle id, const WorldTransform& world, uint32_t layers, Binding& binding);

		World& _world;
		TaskSystem* _tasks{ nullptr };
		WorldPhysicsAttachment* _physics{ nullptr };      // 形状登録簿の持ち主(Initialize で解決)
		std::unique_ptr<PhysicsShapeCache> _shapes{};     // メッシュ形状の共有キャッシュ(本添付物専用の参照カウント)
		std::unique_ptr<PhysicsQueryScene> _scene{};
		std::unordered_map<uint64_t, Binding> _bindings{};
		size_t _pendingCount{ 0 };
	};
}
