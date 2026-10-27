#pragma once
#include <ZnPhysicsIntegration/PhysicsIntegrationApi.h>
#include <ZnPhysicsIntegration/PhysicsShapeCache.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnPhysics/PhysicsCharacter.h>
#include <ZnEngine/Animation/AnimGroundProbe.h> // Foot IK の接地レイの口(実装はこの添付が持つ)
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldBindingSubsystem.h> // 基底(結線層の共通契約。Docs/Design/ComponentBinding.md §4)
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h> // 地形の世代切り替え: 形状の準備(消費者)
#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h>   // 焼き込み配置の世代切り替え: 変わったセクタの Body の準備(消費者)
#include <ZnEngine/Assets/ResPlacedInstances.h>              // TResourcePtr<ResPlacedInstances>(準備中の新世代をピンする)
#include <ZnEngine/Assets/ResTerrain.h> // TResourcePtr<ResTerrain>(準備ジョブが新世代をピンする)
#include <memory>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

#include <ZnCore/Functional/InplaceFunction.h>
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zen
{
	class CharacterControllerComponent;
	class Entity;
	class World;
	class ResourceManager;
	class ResPlacedInstances;
	class PlacedInstancesComponent;
	class WorldAnimationAttachment;

	/**
	* World に添付する**物理アスペクト一式**(WorldRenderAttachment と同形。合成ルートが添付する)。
	* World は Engine 層の文脈のまま(Physics を知らない)、剛体表現はこの添付物が後付けする。
	*
	* 役割:
	*  - component(Collider/RigidBody)⇄ Jolt 剛体の結線(WorldBindingSubsystem の契約: Ready / Ready 後の Added /
	*    変更 / 資産待ちの解除は結線要求として同期点 <see cref="SyncBindings"/> で処理、Removing / Destroyed の解除は即時 =
	*    DestroyEntity 直呼びでも剛体がリークしない)
	*  - 固定タイムステップ(accumulator。Update 位相の tick でゲームロジックの後に実行)
	*  - Dynamic 剛体の transform 書き戻し + 移動通知(描画反映はセッターの MarkChanged → binder flush が自動)
	*
	* 結線済みのプロパティ変更(Docs/Design/ComponentBinding.md §4.4):
	*  - Live(その場更新): RigidBody の質量・摩擦・反発・Interpolate、CharacterController の Interpolate、
	*    Static / Kinematic の姿勢(Transform の変更 → SetBodyTransform)
	*  - Rebind(作り直し): 運動種別・collider の形状 / queryOnly / 衝突プロファイル・メッシュ源・キャラクターの寸法 / 斜面 / 質量 /
	*    プロファイル・ワールドスケール。Dynamic とキャラクターは**物理の姿勢・速度・表示履歴を持ち越す**(Transform は補間値で
	*    最大 1 歩遅れているので、そこから作ると巻き戻る)。Static / Kinematic は常に Transform から
	*  - None: Dynamic の Transform の変更(自分の書き戻し。スケールが変わっていなければ何もしない)
	*
	* 結線条件(優先順):
	*  1. CharacterControllerComponent(剛体系と排他)
	*  2. ColliderComponent 派生を**全部**(Box/Sphere/Capsule/**MeshCollider**)。queryOnly=false は solid
	*     ボディ、queryOnly=true は別の Query ボディ(Sensor)へ、それぞれ複合形状にまとめる(Collision.md §3-5)。
	*     MeshCollider は形状ソース(自身の _shapeSource か同エンティティの StaticMesh)のアセット形状を
	*     共有キャッシュから取る。未ロード/構築中は pending に積み Step() 冒頭で再試行する。
	*  3. 上記が無く TerrainComponent(HeightField)
	*  4. それ以外は結線なし。**StaticMeshComponent 単独は当たらない**(暗黙経路なし。D4)
	* RigidBodyComponent が無ければ Static。結線の要求は OnEntityReady(完成通知。cooked 実体化もエディタ SceneSync も
	* 同じ契約 = EntityCreationAndValues.md)と Ready 後の Added、処理は同期点(Update 位相の先頭の tick と、Step の先頭)。
	* 編集中の World にも剛体は立つ(クエリ/PIE 準備)が、**シミュレーションは BeginPlay〜EndPlay の間だけ**(tick は play 中のみ
	* Step を回す。編集中の World でキャラクターが落ちて編集状態を汚さない。Step() の直接呼び出しは常に進む=テスト/手動駆動)。
	* 形状はワールドスケール焼き込み(メッシュ系は ScaledShape)で生成し、スケール変更・collider 値の変更は作り直し(Rebind)で追従する。
	* メッシュ形状は **PhysicsShapeCache** で共有する(Collision.md D6: Guid×collisionHash×種別。スケールは
	* ボディ側 ScaledShape)。TaskSystem を注入するとワーカー構築になり、構築中のエンティティは pending
	* に積まれて Step() 冒頭の Poll で結線される。
	*/
	class ZNPHYSICSINTEGRATION_API WorldPhysicsAttachment final : public WorldBindingSubsystem, public ITerrainGenerationConsumer,
		public IPlacedGenerationConsumer
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)

	public:
		/** 固定タイムステップ設定。 */
		struct Settings final
		{
			float fixedDeltaSeconds{ 1.0f / 60.0f };
			uint32_t maxStepsPerFrame{ 4 }; // ヒッチ時の spiral-of-death 防止(超過分は捨てる)
		};

		/**
		* World を購読し、Update 位相(priority 100 = 既定 0 のゲーム更新の後)へ固定 tick を登録する。
		* tickScheduler が null なら tick 登録しない(テストは Step() を直接呼ぶ)。
		*/
		WorldPhysicsAttachment(World& world, TickScheduler* tickScheduler, const Settings& settings = {});
		~WorldPhysicsAttachment(); // observer/tick の RAII 解除 + 全剛体破棄

		WorldPhysicsAttachment(const WorldPhysicsAttachment&) = delete;
		WorldPhysicsAttachment& operator=(const WorldPhysicsAttachment&) = delete;

		[[nodiscard]] PhysicsWorld& Physics() noexcept { return _physics; }
		[[nodiscard]] const PhysicsWorld& Physics() const noexcept { return _physics; }
		/** 固定刻みの正本(ゲーム時計の Step 幅もここから読む。Docs/Design/PlayPause.md §8)。 */
		[[nodiscard]] const Settings& GetSettings() const noexcept { return _settings; }
		/** 繰り越し時間(テスト用の読み口。フレーム末で常に 0 ≤ 値 < 固定刻み)。 */
		[[nodiscard]] float Accumulator() const noexcept { return _accumulator; }
		/**
		* 表示補間(Docs/Design/PhysicsDisplayInterpolation.md)の有無。On のとき Transform には直前 2 歩の補間(最大 1 歩遅れ)を毎フレーム書く。
		* Off のとき Transform = 最新の固定ステップの結果(従来)。実効値は CVar `physics.DisplayInterpolation` との AND(切り分け用)。
		* 物理の真実(TryGetCharacterState・PhysicsWorld のボディ)には影響しない。
		*/
		void SetDisplayInterpolation(const bool enabled) noexcept { _displayInterpolation = enabled; }
		[[nodiscard]] bool DisplayInterpolation() const noexcept { return _displayInterpolation; }
		/** メッシュ形状の共有キャッシュ(統計/テスト用の読み口)。 */
		[[nodiscard]] const PhysicsShapeCache& ShapeCache() const noexcept { return _shapes; }
		/** 形状のワーカー構築に使う TaskSystem(null = 同期構築)。合成ルートが注入する。 */
		void SetTaskSystem(TaskSystem* tasks) noexcept { _tasks = tasks; _shapes.SetTaskSystem(tasks); }
		/**
		* 焼き込み配置(PlacedInstancesComponent)の衝突体が型メッシュを Guid で引くための ResourceManager(null = 配置の衝突なし)。
		* 合成ルートが注入する。TResourcePtr の遅延解決と同じく「ロードは起こさない」(binder が要求したものを観測するだけ)。
		*/
		void SetResourceManager(ResourceManager* resources) noexcept { _resources = resources; }
		/** 結線済みの焼き込み配置ボディ数(テスト/統計用)。 */
		[[nodiscard]] size_t PlacedBodyCount() const noexcept;
		/**
		* 結線の待ちの数: 未処理の結線要求 + 資産待ち / 形状の構築待ち(collider のメッシュ・地形・焼き込み配置)の Entity。
		* Play の開始(PlaySessionSubsystem の閉包の待ち)と Collision.md §3-8 の IsReady が読む。
		*/
		[[nodiscard]] size_t PendingBindingCount() const noexcept
		{
			return PendingBindRequestCount() + _pendingMeshBindings.size() + _pendingTerrainBindings.size() + _pendingPlacedBindings.size();
		}
		/** 結線の待ちが無い(= 当たるべき物が全部当たる状態。Collision.md §3-8)。 */
		[[nodiscard]] bool IsReady() const noexcept { return PendingBindingCount() == 0; }
		/** 焼き込み配置の直近の反映(CommitPlacedDelta)の量(テスト / 計測用。§13.17.1)。 */
		struct PlacedCommitStats final
		{
			uint32_t commits{ 0 };        // 反映の回数(累計)
			uint32_t changedSectors{ 0 }; // 直近: 作り直したセクタ数
			uint32_t removedSectors{ 0 }; // 直近: 外したセクタ数
			uint32_t retiredBodies{ 0 };  // 直近: 除去した Body 数
			uint32_t publishedBodies{ 0 };// 直近: 公開した Body 数
		};
		[[nodiscard]] const PlacedCommitStats& GetPlacedCommitStats() const noexcept { return _placedCommitStats; }
		/** entity の焼き込み配置が今結線している product の世代(未結線 = 0)。 */
		[[nodiscard]] uint32_t PlacedBoundGeneration(EntityHandle id) const noexcept;

		/**
		* 地形セクタの HeightField Body を作り直す(地形編集セッションが ResTerrain::MutablePhysicsHeights を
		* 書き換えた後)。sectorOrdinal = LOD0 record 採番順(z 外側 x 内側)。未結線/範囲外は false。
		*/
		bool RebuildTerrainSector(EntityHandle id, uint32_t sectorOrdinal);

		/**
		* 結線の同期点: 形状のワーカー構築の完了を登録し、pending(資産待ち)を再試行し、積まれた結線要求(Ready / Added / 変更)を
		* 処理する(WorldBindingSubsystem::ProcessBindRequests)。tick は毎フレーム Update 位相の**先頭**(priority -100 = 前のフレームに
		* 完成した Entity をゲームロジックより前に結線)と Step の先頭で呼ぶ。Ready 直後に結線を期待するテスト・ツールもこれを呼ぶ。
		*/
		void SyncBindings();

		/**
		* 可変フレーム dt を accumulator へ積み、固定ステップを 0 回以上実行して Dynamic の
		* transform を書き戻す(tick 経由と等価。テスト/手動駆動用)。先頭で <see cref="SyncBindings"/> を行う。
		*/
		void Step(float deltaSeconds);

		/**
		* 物理が transform を書いたエンティティの通知(汎用フック。描画反映は SetLocalTransform の
		* MarkChanged → binder flush が自動で行うため、描画用途の結線は不要になった)。
		*/
		void SetEntityMovedCallback(InplaceFunction<void(EntityHandle)> callback) { _onEntityMoved = std::move(callback); }

		/**
		* 各固定ステップの**直前**に呼ばれるフック(引数 = その固定ステップの dt)。
		*
		* この添付が持つアキュムレータを、シミュレーション位相の唯一の刻みにするための継ぎ目。
		* ゲームプレイ(スクリプトの FixedStep)をここへ結線すると、「スクリプト 1 回 → 物理 1 ステップ」
		* が必ず 1:1 で交互になる。それぞれが独立にアキュムレータを持つと、ヒッチのたびに回数と順序が
		* ズレて、再現の難しい挙動差になる。結線するのは合成ルート(この層は呼び先を知らない)。
		*/
		void SetPreStepCallback(InplaceFunction<void(float)> callback) { _onPreStep = std::move(callback); }

		//--- キャラクター(CharacterControllerComponent で結線されたエンティティ)の操作(Docs/Design/CharacterPhysics.md)。
		//    **この層は移動のロジックを持たない**: ゲーム(C# の固定ステップ)が決めた速度で 1 ステップ解くだけ。
		//    重力の積分・接地・ジャンプ・移動モードはゲーム層(標準の歩行は C# の Character が持つ)。 ---

		/**
		* そのキャラクターを解く速度(ワールド m/s。3 成分とも)。次の固定ステップから効き、次に設定するまで保たれる
		* (重力は掛からない = 掛けるのはゲーム)。未結線 = false。
		*/
		bool SetCharacterVelocity(EntityHandle id, const Vector3f& velocity);

		/** キャラクターの今の状態(前の固定ステップの結果)。 */
		struct CharacterState final
		{
			Vector3f position{ 0.0f, 0.0f, 0.0f };       // カプセル中心
			Vector3f velocity{ 0.0f, 0.0f, 0.0f };       // ソルバが補正した実効速度
			PhysicsGroundState groundState{ PhysicsGroundState::InAir };
			Vector3f groundNormal{ 0.0f, 1.0f, 0.0f };
			Vector3f groundVelocity{ 0.0f, 0.0f, 0.0f }; // 動く足場の速度
		};
		bool TryGetCharacterState(EntityHandle id, CharacterState& outState) const;

		/**
		* 剛体(solid)の**物理の**姿勢(固定ステップの結果。Transform の補間値ではない)。結線が無い / solid 部品が無いときは false。
		* 補間の検証と、物理の真実を読みたい用途のため(PhysicsDisplayInterpolation.md D1)。
		*/
		bool TryGetBodyPose(EntityHandle id, Vector3f& outPosition, Quaternion& outRotation) const;
		/** Query(Sensor)ボディの物理の姿勢(Dynamic では歩ごとに solid へ追従する)。無ければ false。 */
		bool TryGetQueryBodyPose(EntityHandle id, Vector3f& outPosition, Quaternion& outRotation) const;

		/** キャラクターの接地状態(未結線 = false)。 */
		bool TryGetCharacterGroundState(EntityHandle id, PhysicsGroundState& outState) const;

		/** 瞬間移動(位置だけ。速度はそのまま)。Entity の Transform もその場で書き換える。未結線 = false。 */
		bool TeleportCharacter(EntityHandle id, const Vector3f& position);

		/** キャラクターの状態の保存と復元(PhysicsCharacter::SaveState。決定的な再実行の口)。 */
		[[nodiscard]] std::vector<uint8_t> SaveCharacterState(EntityHandle id) const;
		bool RestoreCharacterState(EntityHandle id, Span<const uint8_t> bytes);

		//--- 重なりのイベント(Docs/Design/OverlapEvents.md。受け手 = NotifyOverlaps の Collider)。固定ステップごとに、受け手の形を
		//    物理の確定姿勢で問い合わせて「今重なっている相手」の集合を作り、前のステップとの差分を Begin / End として記録する。
		//    配るのは次の固定ステップの C# の最初(ScriptHost が Take で引き取る)。この層はゲームを呼ばない。 ---

		/** End の理由。 */
		enum class OverlapEndReason : uint8_t
		{
			None = 0,        // Begin
			Left,            // 離れた
			Destroyed,       // 相手(または受け手)の Entity が消えた
			Detached,        // Collider / キャラクターのコンポーネントだけが外れた(Entity は残る)
			SettingsChanged, // 通知を切った・関係が Overlap でなくなった
		};

		/**
		* 重なりのイベント 1 件(組 = 受け手の Collider × 相手の Collider またはキャラクター。無向。両方が受け手ならハンドルの小さい方が receiver)。
		* ハンドルは失効していることがある(相手が先に消えた Begin / End も配る = 受け手は生存を確かめる)。
		*/
		struct OverlapEvent final
		{
			EntityHandle receiver{};
			uint64_t receiverCollider{ 0 }; // ColliderComponent の serial
			EntityHandle other{};
			uint64_t otherComponent{ 0 };   // 相手の ColliderComponent / CharacterControllerComponent の serial
			bool otherIsCharacter{ false };
			bool begin{ true };
			bool initial{ false };          // 両方がそろった最初のステップ(生成・結線・play 開始の直後)から重なっていた
			bool passedThrough{ false };    // 掃きでだけ当たった(O2。今は常に false)
			OverlapEndReason endReason{ OverlapEndReason::None };
		};

		/** 配る前のイベント(記録した順 = 決まった順)。 */
		[[nodiscard]] const std::vector<OverlapEvent>& PendingOverlapEvents() const noexcept { return _overlapEvents; }
		/** 先頭から最大 capacity 件を引き取る(引き取った分は消える)。戻り = 書いた件数。 */
		uint32_t TakeOverlapEvents(OverlapEvent* out, uint32_t capacity);
		/** 今の持続の集合(重なり続けている組)を Initial の Begin として書き出す(ホットリロードの配り直し用)。 */
		void CollectOverlaps(std::vector<OverlapEvent>& out) const;
		/** 持続している組の数(テスト / 統計用)。 */
		[[nodiscard]] size_t OverlapPairCount() const noexcept { return _overlaps.size(); }

		/**
		* 剛体 → 結線元の Entity(レイキャストのヒットをゲームプレイへ返す口。CollisionChannels.md)。
		* collider の solid/query ボディ・地形セクタ・焼き込み配置の Body を引く。未知(キャラクター/手動生成)は無効ハンドル。
		*/
		[[nodiscard]] EntityHandle FindEntityByBody(PhysicsBodyId body) const noexcept;

		/** 結線済み剛体数(テスト/統計用。キャラクターは含まない)。 */
		[[nodiscard]] size_t BindingCount() const noexcept { return _bindings.size(); }

		//--- World 単位のレイ / 箱スイープ(Collision.md §3-8: 編集中も立っている静的ボディへの問い合わせ)---
		/**
		* ボディを引く条件に Entity の情報を足したもの。エディタの床スナップ・配置・川の障害物・C# の QueryCast* が使う。
		*  - includeVisible / includeHidden: 結線元 Entity の IsVisibleInHierarchy で選ぶ(両方 true = 見ない)
		*  - excludeEntities: 結線元 Entity(raw)が入っているボディは候補にしない(選択と子孫など)
		*  - channels / surfaces: PhysicsQueryDesc と同じ(surfaces = 面の意味論。床スナップは true)
		* 表示 / 除外は Collider の結線元(FindEntityByBody)で判定する。地形セクタの Body も結線元で判定し、焼き込み配置の Body は
		* 常に候補(個体の表は Entity 単位で大きく、表示 / 除外の意味が薄い)。
		* 問い合わせの前に <see cref="SyncBindings"/> で結線を同期点まで進めること(Ready 直後・編集直後の反映)。
		*/
		struct QueryFilter final
		{
			bool includeVisible{ true };
			bool includeHidden{ true };
			Span<const uint64_t> excludeEntities{};
			PhysicsQueryChannelFilter channels{};
			bool surfaces{ false };
		};
		struct QueryHit final
		{
			EntityHandle entity{};  // 結線元(地形セクタはその Entity。焼き込み配置は無効)
			PhysicsBodyId body{};
			Vector3f position{ 0.0f, 0.0f, 0.0f };
			Vector3f normal{ 0.0f, 1.0f, 0.0f };
			float fraction{ 1.0f };
			uint8_t objectChannel{ 0 };
		};
		[[nodiscard]] bool CastRay(const Vector3f& origin, const Vector3f& direction, float maxDistance,
			const QueryFilter& filter, QueryHit& outHit) const;
		[[nodiscard]] bool CastBox(const Vector3f& halfExtents, const Vector3f& position, const Quaternion& rotation,
			const Vector3f& direction, float maxDistance, const QueryFilter& filter, QueryHit& outHit) const;

		/** 結線済みキャラクター数(テスト/統計用)。 */
		[[nodiscard]] size_t CharacterCount() const noexcept { return _characters.size(); }

		//--- WorldSubsystem: play 中だけ tick がシミュレーションを進める ---
		void BeginPlay() override;
		void EndPlay() override;

		//--- WorldSubsystem: アニメの Foot IK へ接地レイの口を差し込む(Docs/Design/AnimationLayersIk.md §2-9)---
		/** WorldAnimationAttachment があれば先に初期化させる(口を差し込む相手。無くてもよい)。 */
		void DeclareDependencies(WorldSubsystemDependencyBuilder& builder) const override;
		/** WorldAnimationAttachment があれば接地レイの口(PhysicsWorld::CastRay)を差し込む。 */
		void Initialize(WorldSubsystemCollection& collection) override;
		/** 差し込んだ口を外す(アニメは本添付より後に終了する = 外した後に口を呼ばない)。 */
		void Deinitialize() override;

	protected:
		//--- WorldBindingSubsystem(結線層の契約。Docs/Design/ComponentBinding.md §4.3 / §4.4)---
		/** Collider 派生 / RigidBody / CharacterController / StaticMesh(MeshCollider の形状源)/ Terrain / PlacedInstances。 */
		[[nodiscard]] bool IsRelevant(const EntityComponent& component) const override;
		/**
		* Entity 1 つの結線(冪等。既にあれば作り直し)。優先順: キャラクター → collider 群(solid / query の複合)→ 地形 + 焼き込み配置。
		* Dynamic とキャラクターの作り直しは、解除の前に保存した物理の姿勢・速度・表示履歴から(Transform からではない)。
		*/
		[[nodiscard]] BindResult Bind(EntityHandle id, Entity& entity) override;
		/** 結線を外して剛体を破棄する(未結線は no-op。pending・持ち越し状態も捨てる)。 */
		void Unbind(EntityHandle id) override;
		/** 地形 / 焼き込み配置はその Body 群だけ外す(他方は残る)。collider / 剛体 / コントローラ / StaticMesh は Entity の結線を全部外す。 */
		bool UnbindComponent(EntityHandle id, Entity& entity, EntityComponent& component) override;
		/** §4.4 の分類(署名の比較で Rebind、それ以外はその場更新)。 */
		[[nodiscard]] ChangeAction OnBoundEntityChanged(EntityHandle id, Entity& entity, const EntityChangeRecord& change) override;
		/** collider のメッシュ待ち(_pendingMeshBindings)のうち形状の構築が終わった Entity(参照は持ち越す = _carriedShapeKeys)。 */
		void CollectReadyPending(std::vector<EntityHandle>& out) override;
		/** 持ち越した形状参照を返す(結線側が新たに参照を取った後)。 */
		void OnBindRequestsProcessed() override;

	private:
		/**
		* 表示補間の履歴 = 直前の固定ステップの前後の姿勢(Docs/Design/PhysicsDisplayInterpolation.md §3.2)。
		* 物理の真実は PhysicsWorld / PhysicsCharacter 側(TryGetCharacterState)。Transform には直前 2 歩の補間を毎フレーム書く。
		*/
		struct PoseHistory final
		{
			Vector3f prevPosition{ 0.0f, 0.0f, 0.0f };
			Vector3f currPosition{ 0.0f, 0.0f, 0.0f };
			Quaternion prevRotation{ Quaternion::Identity };
			Quaternion currRotation{ Quaternion::Identity };

			void Reset(const Vector3f& position, const Quaternion& rotation) noexcept
			{
				prevPosition = currPosition = position;
				prevRotation = currRotation = rotation;
			}
			/** α で補間した姿勢(位置は線形・回転は短い方の弧を等速で進む Slerp)。 */
			void Interpolate(float alpha, Vector3f& outPosition, Quaternion& outRotation) const noexcept;
			void Push(const Vector3f& position, const Quaternion& rotation) noexcept
			{
				prevPosition = currPosition; prevRotation = currRotation;
				currPosition = position; currRotation = rotation;
			}
			void Hold() noexcept { prevPosition = currPosition; prevRotation = currRotation; } // 動いていない歩
		};

		struct BodyBinding final
		{
			PhysicsBodyId body{};      // solid(無効 = solid 部品なし)
			PhysicsBodyId queryBody{}; // queryOnly 部品(Sensor)。無効 = なし
			// 部品番号 → Collider の serial(ボディごと。重なりのヒットから相手の Collider を引く。OverlapEvents.md §1.5 b)。
			std::vector<uint64_t> solidParts{};
			std::vector<uint64_t> queryParts{};
			PhysicsCollisionProfile solidProfile{}; // ボディの実効プロファイル(関係の判定。C7 = 最初の部品)
			PhysicsCollisionProfile queryProfile{};
			/** 受け手(NotifyOverlaps の Collider)。serial の順。 */
			struct Receiver final
			{
				bool query{ false };  // queryBody の部品か
				uint32_t part{ 0 };
				uint64_t serial{ 0 };
			};
			std::vector<Receiver> receivers{};
			bool dynamic{ false };     // 書き戻し対象(Dynamic のみ)
			bool interpolate{ true };  // RigidBodyComponent::Interpolate(false = 最新の歩をそのまま書く)
			std::vector<PhysicsShapeKey> shapeKeys{}; // 共有形状の参照(Unbind で Release)
			PoseHistory history{};     // Dynamic だけ使う
			// 作り直しの判定(ComponentBinding.md §4.4): 結線時の署名(運動種別・collider の形状 / queryOnly / プロファイル /
			// メッシュ源・ワールドスケール)。変更が届いたら今の署名と比べ、違えば Rebind。
			uint64_t signature{ 0 };
			// 結線時のワールドスケール(署名に含まれる値。Transform だけの変更 = 自分の部品が触られていない時は署名を計算せず、これだけ比べる)。
			Vector3f worldScale{ 1.0f, 1.0f, 1.0f };
			// その場更新した値(同じ値を Jolt へ毎回書かないため)。
			float massKg{ 0.0f };
			float friction{ 0.5f };
			float restitution{ 0.0f };
		};

		/** キャラクター結線(仮想キャラクター + 次ステップへの入力)。 */
		struct CharacterBinding final
		{
			std::unique_ptr<PhysicsCharacter> character{};
			uint64_t serial{ 0 };                  // CharacterControllerComponent の serial(重なりの組の同一性)
			PhysicsCollisionProfile profile{};     // 関係の判定(受け手との Overlap)
			Vector3f velocity{ 0.0f, 0.0f, 0.0f }; // ゲームが決めた速度(毎ステップ適用・次の設定まで保持)
			PoseHistory history{};                 // 位置だけ使う(回転は物理が書かない = 公開時に Entity の回転を添える)
			bool interpolate{ true };              // CharacterControllerComponent::Interpolate
			uint64_t signature{ 0 };               // 寸法・斜面・質量・プロファイル(違えば Rebind)
		};

		/**
		* 作り直し(Rebind)で持ち越す物理の状態(ComponentBinding.md §4.3)。Dynamic 剛体とキャラクターだけ。解除の**前**に保存し、
		* 新しい実体の初期値に使って消費する(Bound / NotNeeded / Failed で捨てる。Pending = 資産待ちの間は保持)。
		* Transform は表示補間の値で物理より最大 1 歩遅れているので、そこから作ると物理が巻き戻る。
		*/
		struct RebindState final
		{
			bool hasBody{ false };
			Vector3f position{ 0.0f, 0.0f, 0.0f };
			Quaternion rotation{ Quaternion::Identity };
			Vector3f linearVelocity{ 0.0f, 0.0f, 0.0f };
			Vector3f angularVelocity{ 0.0f, 0.0f, 0.0f };
			PoseHistory history{};
			bool hasCharacter{ false };
			std::vector<uint8_t> characterState{}; // PhysicsCharacter::SaveState(位置・速度・接地)
			Vector3f characterVelocity{ 0.0f, 0.0f, 0.0f };
			PoseHistory characterHistory{};
		};

		/** Rebind の前に Dynamic / キャラクターの状態を保存する(無ければ何もしない)。 */
		void SaveRebindState(EntityHandle id);
		/** 結線時の署名(Rebind の判定用)。 */
		[[nodiscard]] uint64_t ComputeBodySignature(Entity& entity, const Vector3f& worldScale) const;
		[[nodiscard]] static uint64_t ComputeCharacterSignature(const CharacterControllerComponent& controller);
		/** Entity の結線を全部外す(未結線は no-op)。keepRebindState = Bind の作り直し(保存した状態を残す)。 */
		void UnbindEntity(EntityHandle id, bool keepRebindState);

		/** 各固定ステップの直後: アクティブな Dynamic 剛体とキャラクターの履歴を 1 歩進める(スリープ中は Hold)。Query ボディも追従させる。 */
		void CaptureStepPoses();

		//--- 重なりのイベント(OverlapEvents.md §3-3)---
		/**
		* 組の鍵(無向。a = (Entity, serial) の小さい方。**通知の設定に依らない** = 片側の通知を切っても同じ組のまま)。
		* std::map の順 = 配る順(§1-5)。どちらが受け手かは OverlapPairInfo。
		*/
		struct OverlapKey final
		{
			uint64_t entityA{ 0 };
			uint64_t serialA{ 0 };
			uint64_t entityB{ 0 };
			uint64_t serialB{ 0 };
			[[nodiscard]] bool operator<(const OverlapKey& o) const noexcept
			{
				return std::tie(entityA, serialA, entityB, serialB) < std::tie(o.entityA, o.serialA, o.entityB, o.serialB);
			}
		};
		struct OverlapPairInfo final
		{
			bool receiverIsA{ true };      // 受け手が a 側か(両方なら a。相手がキャラクターなら受け手は必ず Collider の側)
			bool otherIsCharacter{ false }; // 受け手でない側が仮想キャラクター
		};
		/** 組 + 情報 → イベントの受け手 / 相手の欄。 */
		/** 公開する順(§1-5): 受け手 Entity, 受け手 Collider, 相手 Entity, 相手 Collider の昇順。 */
		[[nodiscard]] static bool PublicOverlapOrder(const OverlapEvent& a, const OverlapEvent& b) noexcept;
		static void FillOverlapEvent(OverlapEvent& out, const OverlapKey& key, const OverlapPairInfo& info) noexcept;
		/**
		* 受け手ごとの問い合わせで集合を作り、前の集合との差分を Begin / End に記録する。各固定ステップの末尾(姿勢の確定後)と、
		* 参加の始まり(結線・通知の有効化)があった同期点(基準の問い合わせ = §1.5 e。その時の姿勢で Initial を出す)。
		*/
		void UpdateOverlaps();
		/** 消えた組の End の理由(§1.5 c)。 */
		[[nodiscard]] OverlapEndReason ClassifyOverlapEnd(const OverlapKey& key, const OverlapPairInfo& info) const;
		/** entity の Collider のうち NotifyOverlaps のものを受け手として集める(部品表から番号を引く)。 */
		static void CollectReceivers(const Entity& entity, BodyBinding& binding);
		/** binding の部品表に serial があるか(query = どちらのボディか、part = 部品番号)。 */
		[[nodiscard]] static bool FindPart(const BodyBinding& binding, uint64_t serial, bool& outQuery, uint32_t& outPart) noexcept;
		/** 瞬間移動・復元: 履歴を捨てて(前の位置から滑らない)その場で Transform へ書く。 */
		void SnapCharacterTransform(EntityHandle id, CharacterBinding& binding, const Vector3f& position);
		/** 補間の割合 = 繰り越し時間 ÷ 固定刻み(0 ≤ α < 1)。補間 Off(SetDisplayInterpolation / CVar)のときは 1(最新の歩)。 */
		[[nodiscard]] float DisplayAlpha() const noexcept;

		/**
		* キャラクターの 1 固定ステップ: ゲームが決めた速度で collide & slide を解く(速度の合成はしない)。
		* 順序は Entity の順(_characters は順序つき)= 同じ入力から同じ結果。
		*/
		void UpdateCharacters(float fixedDeltaSeconds);

		/**
		* 毎フレームの書き戻し(Dynamic + キャラクター): 直前 2 歩を α で補間した姿勢を Transform へ。歩を進めないフレームも α が進むので
		* 毎フレーム呼ぶ。今の Transform の合成値と見分けがつかない(スリープ中・Pause 中)ものは書かない = MarkChanged を撒かない
		* (親が動いてワールド姿勢がずれたときは書き直す)。
		*/
		void WriteBackTransforms();

		/** 物理のワールド position/rotation を TransformComponent へ書き戻して移動通知する。 */
		void WriteBackEntityTransform(EntityHandle id, const Vector3f& position, const Quaternion* rotation);

		/**
		* collider 群(solid/query)の結線。Pending(未ロード/構築中)なら参照を _pendingShapeKeys に残す。
		* NotNeeded = 当たる部品が無い(全部 PolicyNone 等)。Failed = ボディ生成に失敗。
		*/
		[[nodiscard]] BindResult TryBindColliders(Entity& entity, EntityHandle id);

		/** Terrain(HeightField。セクタ = 1 Static Body)の結線を試みる(未ロードなら pending)。 */
		bool TryBindTerrain(Entity& entity, EntityHandle id);

		/**
		* 焼き込み配置(PlacedInstancesComponent。ProceduralLandscape.md §6.5「衝突体」)の結線: collision=Static の型の個体を
		* 共有形状(PhysicsShapeCache)の Static Body として登録する(個体 1 = Body 1。essential は品質 tier に依らず登録)。
		* product/型メッシュ/形状が未解決なら pending。
		*/
		bool TryBindPlacedInstances(Entity& entity, EntityHandle id);

		/** 地形だけの pending 再試行(ResTerrain 未ロード)。配置の Body には触らない。 */
		void RetryPendingTerrainBindings();

		/**
		* 焼き込み配置だけの pending 再試行(地形の Body は作り直さない)。形状の構築完了(shapesReady)か
		* 一定 poll 間隔ごとにだけ回す(何も変わっていないのに毎フレーム全個体を組み直さない)。
		*/
		void RetryPendingPlacedBindings(bool shapesReady);

		/**
		* 結線済み配置の product が差し替わった(ベイク後の再ロード = インスタンス/世代が変わった)なら、
		* 旧 Body を外して新しい product で結線し直す。毎 poll 呼ぶ(比較のみで軽い)。
		*/
		void ValidatePlacedProducts();
		/**
		* 地形のリソースが読み直された(保存 → 再 cook / エディタのライブ cook)なら、Body を新しい物理高さで結線し直す。
		* Body は結線時の ResTerrain の物理高さから作るので、読み直しを見ないと表示だけ新しく当たりは古いまま残る。
		*/
		void ValidateTerrainResources();

		/** 地形セクタ Body 群を外す(未結線は no-op)。 */
		void UnbindTerrain(uint64_t entityRaw);

		//--- 地形の世代切り替え(ResourceGenerationSwap.md §2.2): 準備 = 全セクタの HeightField 形状構築(ワールドに触れない・
		//    失敗し得る)。公開(Body の登録 + 旧 Body の除去)は採用後の ValidateTerrainResources → TryBindTerrain が
		//    準備済みの形状で 1 つの物理ステップ境界に一括して行う(≒0.1 ms)。
		[[nodiscard]] TerrainGenerationPrepareState PrepareTerrainGeneration(EntityHandle id, const ResTerrain& next) override;
		void DiscardTerrainGeneration(EntityHandle id) override;
		/** 採用判断サブシステム(World にあれば)へ消費者登録する(初回の poll で 1 回)。 */
		void EnsureAdoptionRegistered();

		/** 焼き込み配置の Body 群・共有形状参照・pending を外す(未結線は no-op)。 */
		void UnbindPlacedInstances(uint64_t entityRaw);

		//--- 焼き込み配置の差分反映(ProceduralLandscape.md §13.17.1): Body はセクタごとに持ち、product が変わったら
		//    **変わったセクタだけ** Body を公開せずに作り(準備)、採用時に旧 Body の一括除去 + 新 Body の一括公開を 1 回で行う。
		//    同一性 = セクタの結果ハッシュ × 型の署名(メッシュの資産 ID と世代・当たりのハッシュ・種類)× 平行移動。
		[[nodiscard]] GenerationPrepareState PreparePlacedGeneration(EntityHandle id, const ResPlacedInstances& next) override;
		void DiscardPlacedGeneration(EntityHandle id) override;

		/** 形状の構築完了登録 + 地形 / 配置の pending 再試行と読み直しの検出(シミュレーションの有無に関わらず毎 tick 進める)。 */
		void PollBindings();

		World& _world;
		TickScheduler* _tickScheduler{ nullptr };
		Settings _settings{};
		std::unique_ptr<IAnimGroundProbe> _animGroundProbe{};      // Foot IK の接地レイの口(PhysicsWorld::CastRay)
		WorldAnimationAttachment* _animation{ nullptr };            // 口を差し込んだ相手(Deinitialize で外す)
		bool _displayInterpolation{ true };                         // この World の補間の有無(CVar physics.DisplayInterpolation と AND)
		PhysicsWorld _physics;
		std::unordered_map<uint64_t, BodyBinding> _bindings{};        // EntityHandle raw → 剛体
		/** ボディ → 結線元(collider の solid / query ボディだけ。重なりのヒットと FindEntityByBody の表引き)。 */
		struct BodyRef final
		{
			uint64_t entity{ 0 };
			bool query{ false };
		};
		std::unordered_map<uint32_t, BodyRef> _bodyToEntity{};
		std::map<OverlapKey, OverlapPairInfo> _overlaps{};  // 持続の集合(前のステップに重なっていた組)
		std::vector<OverlapEvent> _overlapEvents{};         // 配る前のイベント(配り手が Take で引き取る)
		std::unordered_set<uint64_t> _overlapNewcomers{};   // 前の更新より後に結線した Entity(その組の Begin は Initial)
		bool _overlapBaseline{ true };                      // 次の更新は全部が参加の始まり(初回・play 開始)= Begin は全部 Initial
		bool _overlapOverflowWarned{ false };
		// EntityHandle raw → 地形セクタ Body 群。**添字 = LOD0 セクタ採番順**(生成に失敗したセクタも無効 id で枠を残す。
		// 詰めると以後の添字がずれ、RebuildTerrainSector が別セクタの Body を差し替える)。
		std::unordered_map<uint64_t, std::vector<PhysicsBodyId>> _terrainBodies{};
		struct TerrainBindingSource final
		{
			const void* terrain{ nullptr }; // 結線した ResTerrain(同一性の比較だけに使う)
			uint32_t generation{ 0 };
		};
		std::unordered_map<uint64_t, TerrainBindingSource> _terrainBoundSources{}; // entity → 結線した地形リソース
		/** ワーカーで走る形状構築(PhysicsWorld::CookShape は純関数)。pin が新世代を生かす(bulk は読むだけ)。 */
		struct TerrainPrepareJob final
		{
			TResourcePtr<ResTerrain> pin{};
			std::vector<PhysicsCookedShape> shapes{}; // LOD0 セクタ採番順(構築失敗は IsValid()==false のまま枠を残す)
			std::vector<Vector3f> offsets{};          // セクタ原点(heightOffset。Body 位置の計算用)
			bool allValid{ false };
			double cookMs{ 0.0 };
		};
		struct PreparedTerrain final
		{
			const ResTerrain* terrain{ nullptr }; // 準備した新世代(同一性の比較だけに使う)
			uint32_t generation{ 0 };
			std::shared_ptr<TerrainPrepareJob> job{};
			TaskHandle task{};      // ワーカー構築(同期構築なら無効)
			bool complete{ false }; // 構築が終わった(job の中身を読んでよい)
		};
		std::unordered_map<uint64_t, PreparedTerrain> _preparedTerrains{}; // entity → 採用待ちの新世代の形状(_physics より後に破棄)
		TaskSystem* _tasks{ nullptr }; // 非所有(null = 同期構築)
		WorldTerrainGenerationAdoption* _adoption{ nullptr }; // 非所有(World の採用判断サブシステム。無ければ null)
		bool _adoptionChecked{ false };
		/** セクタ 1 つの Body 群と、それを作った時の署名(= 同じなら作り直さない)。 */
		struct PlacedSectorBodies final
		{
			std::vector<PhysicsBodyId> bodies{};
			uint64_t signature{ 0 };
		};
		struct PlacedBinding final
		{
			std::unordered_map<uint64_t, PlacedSectorBodies> sectors{}; // PlacedSectorKey → Body 群(当たる個体の無いセクタは持たない)
			std::vector<PhysicsShapeKey> shapeKeys{};
			std::vector<uint64_t> typeSignatures{}; // 型ごとの署名(0 = 当てない型)
			// 結線に使った product の実体(比較専用。逆参照しない)と世代。
			const ResPlacedInstances* product{ nullptr };
			uint32_t generation{ 0 };
			uint64_t salt{ 0 }; // 平行移動など全セクタに効く値
		};
		/** 準備済みの差分(変わったセクタの**未公開** Body)。採用で CommitPlacedDelta が一括で公開する。 */
		struct PlacedDelta final
		{
			TResourcePtr<ResPlacedInstances> next{}; // 準備した新世代(ピン)
			uint32_t generation{ 0 };
			const ResPlacedInstances* baseProduct{ nullptr }; // 差分の基準にした結線(Commit 時に変わっていたら作り直す)
			uint32_t baseGeneration{ 0 };
			std::unordered_map<uint64_t, PlacedSectorBodies> built{}; // 変わったセクタ → 未公開 Body
			std::vector<uint64_t> removed{};                          // 無くなったセクタ
			std::unordered_map<uint64_t, uint64_t> signatures{};      // 新世代の全セクタの署名
			std::vector<PhysicsShapeKey> shapeKeys{};
			std::vector<uint64_t> typeSignatures{};
			uint64_t salt{ 0 };
			GenerationPrepareState state{ GenerationPrepareState::Preparing };
		};
		/** next への差分を準備する(基準 = 今の結線。無ければ全セクタ)。形状が構築中なら Preparing(旧 Body はそのまま)。 */
		[[nodiscard]] GenerationPrepareState BuildPlacedDelta(Entity& entity, EntityHandle id, const TResourcePtr<ResPlacedInstances>& next, PlacedDelta& out);
		/** 準備済みの差分を採用する: 旧 Body(変わった / 無くなったセクタ)を一括除去 → 新 Body を一括公開。 */
		void CommitPlacedDelta(uint64_t entityRaw, PlacedDelta&& delta);
		/** 準備を捨てる(未公開 Body の破棄 + 形状参照の解放)。 */
		void DiscardPlacedDelta(PlacedDelta& delta);
		/** 結線が今従うべき product(採用判断があれば component の世代 = 採用済み。無ければ正本)。 */
		[[nodiscard]] TResourcePtr<ResPlacedInstances> PlacedProductToFollow(const PlacedInstancesComponent& component) const;
		std::unordered_map<uint64_t, PlacedBinding> _placedBodies{}; // EntityHandle raw → 焼き込み配置の Body 群(セクタ単位)
		std::unordered_map<uint64_t, PlacedDelta> _placedPrepared{}; // EntityHandle raw → 採用待ちの差分
		WorldPlacedGenerationAdoption* _placedAdoption{ nullptr };   // 非所有(無ければ null = 正本へ自分で切り替える)
		PlacedCommitStats _placedCommitStats{};
		ResourceManager* _resources{ nullptr };
		std::map<uint64_t, CharacterBinding> _characters{}; // EntityHandle raw → 仮想キャラクター(順序つき = 更新の順が決まる)
		std::unordered_map<uint64_t, RebindState> _rebindState{};     // 作り直し待ちの持ち越し状態(§4.3。Pending の間だけ残る)
		std::unordered_set<uint64_t> _pendingMeshBindings{};          // メッシュロード/形状構築待ちの結線
		std::unordered_map<uint64_t, std::vector<PhysicsShapeKey>> _pendingShapeKeys{}; // 形状構築待ちで参照を握っている key 群
		// 待ちが解けた Entity の形状参照の持ち越し(CollectReadyPending → Bind の間。手放すと参照 0 → 破棄 → 再構築の空回り)。
		std::unordered_map<uint64_t, std::vector<PhysicsShapeKey>> _carriedShapeKeys{};
		std::unordered_set<uint64_t> _pendingTerrainBindings{};       // ResTerrain ロード待ちの地形結線
		std::unordered_set<uint64_t> _pendingPlacedBindings{};        // product/型メッシュ/形状待ちの配置結線
		uint32_t _placedRetryCountdown{ 0 };                           // 0 = 次の poll で配置 pending を再試行
		PhysicsShapeCache _shapes{ _physics, nullptr };                // _physics より後に宣言(先に破棄)
		bool _playing{ false };                                        // BeginPlay〜EndPlay(tick 駆動の Step ゲート)

		TickFunction _bindTick{};  // Update の先頭(priority -100): 結線の同期点(前のフレームの Ready / Added をゲームロジックより前に)
		TickFunction _fixedTick{}; // Update の末尾(priority 100): play 中の Step
		float _accumulator{ 0.0f };
		InplaceFunction<void(EntityHandle)> _onEntityMoved{};
		InplaceFunction<void(float)> _onPreStep{}; // 各固定ステップ直前(合成ルートがスクリプトへ結線)
	};

	/** World の物理添付を引く(**添付済みが前提**の文脈用。未添付は check 失敗)。 */
	[[nodiscard]] ZNPHYSICSINTEGRATION_API WorldPhysicsAttachment& GetWorldPhysicsAttachment(World& world);
}
