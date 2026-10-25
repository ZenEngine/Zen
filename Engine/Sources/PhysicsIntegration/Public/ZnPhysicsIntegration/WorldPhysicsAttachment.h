#pragma once
#include <ZnPhysicsIntegration/PhysicsIntegrationApi.h>
#include <ZnPhysicsIntegration/PhysicsShapeCache.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnPhysics/PhysicsCharacter.h>
#include <ZnEngine/Animation/AnimGroundProbe.h> // Foot IK の接地レイの口(実装はこの添付が持つ)
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h> // 基底(per-world サブシステム)
#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h> // 地形の世代切り替え: 形状の準備(消費者)
#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h>   // 焼き込み配置の世代切り替え: 変わったセクタの Body の準備(消費者)
#include <ZnEngine/Assets/ResPlacedInstances.h>              // TResourcePtr<ResPlacedInstances>(準備中の新世代をピンする)
#include <ZnEngine/Assets/ResTerrain.h> // TResourcePtr<ResTerrain>(準備ジョブが新世代をピンする)
#include <memory>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

#include <ZnCore/Functional/InplaceFunction.h>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zen
{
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
	*  - component(Collider/RigidBody)⇄ Jolt 剛体の結線(WorldObserver の RAII 購読 =
	*    DestroyEntity 直呼びでも剛体がリークしない)
	*  - 固定タイムステップ(accumulator。Update 位相の tick でゲームロジックの後に実行)
	*  - Dynamic 剛体の transform 書き戻し + 移動通知(描画反映はセッターの MarkChanged → binder flush が自動)
	*
	* 結線条件(優先順):
	*  1. CharacterControllerComponent(剛体系と排他)
	*  2. ColliderComponent 派生を**全部**(Box/Sphere/Capsule/**MeshCollider**)。queryOnly=false は solid
	*     ボディ、queryOnly=true は別の Query ボディ(Sensor)へ、それぞれ複合形状にまとめる(Collision.md §3-5)。
	*     MeshCollider は形状ソース(自身の _shapeSource か同エンティティの StaticMesh)のアセット形状を
	*     共有キャッシュから取る。未ロード/構築中は pending に積み Step() 冒頭で再試行する。
	*  3. 上記が無く TerrainComponent(HeightField)
	*  4. それ以外は結線なし。**StaticMeshComponent 単独は当たらない**(暗黙経路なし。D4)
	* RigidBodyComponent が無ければ Static。結線タイミングは OnEntityReady(完成通知。cooked 実体化も
	* エディタ SceneSync も同じ契約 = EntityAssembly.md)。編集中の World にも剛体は立つ(クエリ/PIE 準備)が、
	* **シミュレーションは BeginPlay〜EndPlay の間だけ**(tick は play 中のみ Step を回す。編集中の World で
	* キャラクターが落ちて編集状態を汚さない。Step() の直接呼び出しは常に進む=テスト/手動駆動)。
	* MVP 制約: 形状はワールドスケール焼き込み(メッシュ系は ScaledShape)で生成し、以後のスケール
	* 変更・collider 値の live 変更には追従しない(re-bind で反映)。
	* メッシュ形状は **PhysicsShapeCache** で共有する(Collision.md D6: Guid×collisionHash×種別。スケールは
	* ボディ側 ScaledShape)。TaskSystem を注入するとワーカー構築になり、構築中のエンティティは pending
	* に積まれて Step() 冒頭の Poll で結線される。
	*/
	class ZNPHYSICSINTEGRATION_API WorldPhysicsAttachment final : public WorldSubsystem, public WorldObserver, public ITerrainGenerationConsumer,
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
		* エンティティを物理へ結線する(ColliderComponent 派生が無ければ no-op)。結線済みなら
		* 一度外して作り直す(collider 値変更の反映もこれで行う)。
		*/
		void BindEntity(Entity& entity, EntityHandle id);

		/** 結線を外して剛体を破棄する(未結線は no-op)。 */
		void UnbindEntity(EntityHandle id);

		/**
		* 可変フレーム dt を accumulator へ積み、固定ステップを 0 回以上実行して Dynamic の
		* transform を書き戻す(tick 経由と等価。テスト/手動駆動用)。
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

		/**
		* 剛体 → 結線元の Entity(レイキャストのヒットをゲームプレイへ返す口。CollisionChannels.md)。
		* collider の solid/query ボディ・地形セクタ・焼き込み配置の Body を引く。未知(キャラクター/手動生成)は無効ハンドル。
		*/
		[[nodiscard]] EntityHandle FindEntityByBody(PhysicsBodyId body) const noexcept;

		/** 結線済み剛体数(テスト/統計用。キャラクターは含まない)。 */
		[[nodiscard]] size_t BindingCount() const noexcept { return _bindings.size(); }

		/** 結線済みキャラクター数(テスト/統計用)。 */
		[[nodiscard]] size_t CharacterCount() const noexcept { return _characters.size(); }

		//--- WorldSubsystem: play 中だけ tick がシミュレーションを進める ---
		void BeginPlay() override;
		void EndPlay() override;

		//--- WorldObserver(World の直接操作でも剛体をリークさせない自動後始末)---
		void OnEntityReady(EntityHandle id, Entity& entity) override;
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;

		//--- WorldSubsystem: アニメの Foot IK へ接地レイの口を差し込む(Docs/Design/AnimationLayersIk.md §2-9)---
		/** WorldAnimationAttachment があれば先に初期化させる(口を差し込む相手。無くてもよい)。 */
		void DeclareDependencies(WorldSubsystemDependencyBuilder& builder) const override;
		/** WorldAnimationAttachment があれば接地レイの口(PhysicsWorld::CastRay)を差し込む。 */
		void Initialize(WorldSubsystemCollection& collection) override;
		/** 差し込んだ口を外す(アニメは本添付より後に終了する = 外した後に口を呼ばない)。 */
		void Deinitialize() override;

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
			bool dynamic{ false };     // 書き戻し対象(Dynamic のみ)
			bool interpolate{ true };  // RigidBodyComponent::Interpolate(false = 最新の歩をそのまま書く)
			std::vector<PhysicsShapeKey> shapeKeys{}; // 共有形状の参照(Unbind で Release)
			PoseHistory history{};     // Dynamic だけ使う
		};

		/** キャラクター結線(仮想キャラクター + 次ステップへの入力)。 */
		struct CharacterBinding final
		{
			std::unique_ptr<PhysicsCharacter> character{};
			Vector3f velocity{ 0.0f, 0.0f, 0.0f }; // ゲームが決めた速度(毎ステップ適用・次の設定まで保持)
			PoseHistory history{};                 // 位置だけ使う(回転は物理が書かない = 公開時に Entity の回転を添える)
			bool interpolate{ true };              // CharacterControllerComponent::Interpolate
		};

		/** 各固定ステップの直後: アクティブな Dynamic 剛体とキャラクターの履歴を 1 歩進める(スリープ中は Hold)。Query ボディも追従させる。 */
		void CaptureStepPoses();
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

		/** collider 群(solid/query)の結線。pending(未ロード/構築中)なら参照を _pendingShapeKeys に残して false。 */
		bool TryBindColliders(Entity& entity, EntityHandle id);

		/** Terrain(HeightField。セクタ = 1 Static Body)の結線を試みる(未ロードなら pending)。 */
		bool TryBindTerrain(Entity& entity, EntityHandle id);

		/**
		* 焼き込み配置(PlacedInstancesComponent。ProceduralLandscape.md §6.5「衝突体」)の結線: collision=Static の型の個体を
		* 共有形状(PhysicsShapeCache)の Static Body として登録する(個体 1 = Body 1。essential は品質 tier に依らず登録)。
		* product/型メッシュ/形状が未解決なら pending。
		*/
		bool TryBindPlacedInstances(Entity& entity, EntityHandle id);

		/** pending(collider のメッシュ未ロード/形状構築中で結線できなかったエンティティ)の再試行。Step() 冒頭で呼ぶ。 */
		void RetryPendingMeshBindings();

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

		/** 形状の構築完了登録 + pending 結線の再試行(シミュレーションの有無に関わらず毎 tick 進める)。 */
		void PollBindings();

		World& _world;
		TickScheduler* _tickScheduler{ nullptr };
		Settings _settings{};
		std::unique_ptr<IAnimGroundProbe> _animGroundProbe{};      // Foot IK の接地レイの口(PhysicsWorld::CastRay)
		WorldAnimationAttachment* _animation{ nullptr };            // 口を差し込んだ相手(Deinitialize で外す)
		bool _displayInterpolation{ true };                         // この World の補間の有無(CVar physics.DisplayInterpolation と AND)
		PhysicsWorld _physics;
		std::unordered_map<uint64_t, BodyBinding> _bindings{};        // EntityHandle raw → 剛体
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
		std::unordered_set<uint64_t> _pendingMeshBindings{};          // メッシュロード/形状構築待ちの結線
		std::unordered_map<uint64_t, std::vector<PhysicsShapeKey>> _pendingShapeKeys{}; // 形状構築待ちで参照を握っている key 群
		std::unordered_set<uint64_t> _pendingTerrainBindings{};       // ResTerrain ロード待ちの地形結線
		std::unordered_set<uint64_t> _pendingPlacedBindings{};        // product/型メッシュ/形状待ちの配置結線
		uint32_t _placedRetryCountdown{ 0 };                           // 0 = 次の poll で配置 pending を再試行
		PhysicsShapeCache _shapes{ _physics, nullptr };                // _physics より後に宣言(先に破棄)
		bool _playing{ false };                                        // BeginPlay〜EndPlay(tick 駆動の Step ゲート)

		TickFunction _fixedTick{};
		float _accumulator{ 0.0f };
		InplaceFunction<void(EntityHandle)> _onEntityMoved{};
		InplaceFunction<void(float)> _onPreStep{}; // 各固定ステップ直前(合成ルートがスクリプトへ結線)
	};

	/** World の物理添付を引く(**添付済みが前提**の文脈用。未添付は check 失敗)。 */
	[[nodiscard]] ZNPHYSICSINTEGRATION_API WorldPhysicsAttachment& GetWorldPhysicsAttachment(World& world);
}
