#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/WorldSubsystem.h> // 基底(per-world サブシステム)
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <unordered_map>
#include <vector>

namespace zen
{
	class World;

	/** gameplay が保持するアクション再生ハンドル(entity+serial。stale は no-op)。 */
	struct AnimActionHandle final
	{
		uint64_t entityRaw{ 0 };
		uint32_t serial{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return serial != 0; }
	};

	/**
	* World に添付する**アニメーションアスペクト**(WorldPhysicsAttachment と同形。合成ルートが添付)。
	* 3 層の最下段=オーケストレータ: 評価順序と実行だけを持ち、
	*  - 評価の中核(AnimGraphInstance 相当)は v1 では「単一クリップサンプラ」(SampleClip/Compose の
	*    純関数群 = AnimSampling.h)。ブレンド/ステートマシンはこの段の差し替えで載る(palette 以降不変)
	*  - gameplay 面(AnimationController 相当)は PlayAction/StopAction(priority 最高が全取り。
	*    アクション無しは AnimationComponent の既定クリップ)
	* ポーズは PreRender tick で評価し、描画への受け渡し(palette/bounds)は生 float API
	* (BuildPalette/BuildSweptBounds)で binder(RenderIntegration)が引く=Engine は Renderer を知らない。
	* 制限(v1): ルートモーションの entity transform 適用は未実装(_applyRootMotion は予約)。
	* ソケット読みは PreRender 評価後の値=Update 位相から読むと前フレーム値。
	*/
	class ZNENGINE_API WorldAnimationAttachment final : public WorldSubsystem, public WorldObserver
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー

	public:
		WorldAnimationAttachment(World& world, TickScheduler* tickScheduler, ResourceManager& resources);
		~WorldAnimationAttachment();

		WorldAnimationAttachment(const WorldAnimationAttachment&) = delete;
		WorldAnimationAttachment& operator=(const WorldAnimationAttachment&) = delete;

		/** SkinnedMeshComponent を持つ entity を評価対象にする(冪等)。OnEntityReady からも呼ばれる。 */
		void BindEntity(EntityId id, Entity& entity);

		/** 全対象のポーズを評価する(PreRender tick 本体。テストは直接呼べる)。 */
		void EvaluatePoses(float deltaSeconds);

		//--- AnimationController(gameplay 面。priority 最高のアクションが全取り)---
		AnimActionHandle PlayAction(EntityId id, TResourcePtr<ResAnimClip> clip,
			int32_t priority, bool loop, float rate = 1.0f);
		void StopAction(AnimActionHandle handle);
		[[nodiscard]] bool IsActionPlaying(AnimActionHandle handle) const;

		//--- 描画への受け渡し(binder が毎フレーム引く生 float API)---

		/**
		* skin palette(row-major 3x4 × skinJoint 数)を out12PerJoint(12×N float)へ書く。
		* palette = model(pathHash で引いた joint)∘ inverseBind。評価済みポーズが無ければ false
		* (binder は identity のまま=変形なし)。
		*/
		[[nodiscard]] bool BuildPalette(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> inverseBind12,
			float* out12PerJoint) const;

		/**
		* swept 境界(前∪現ポーズの jointPos ± jointBounds の合成球)。二相オクルージョンが
		* 「prev transform × 現 bounds」で引くための保守化。false = ポーズ無し(呼び側フォールバック)。
		*/
		[[nodiscard]] bool BuildSweptBounds(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> jointBounds,
			Vector3f& outCenter, float& outRadius) const;

		//--- ソケット(名前指定。model 空間=シーングローバル m。entity transform は identity 契約)---
		[[nodiscard]] bool TryGetSocketTransform(EntityId id, uint64_t jointPathHash, AnimTransform& outModel) const;
		[[nodiscard]] int32_t FindJointIndex(EntityId id, uint64_t jointPathHash) const;

		//--- WorldObserver ---
		void OnEntityReady(EntityId id, Entity& entity) override;
		void OnEntityDestroyed(EntityId id, Entity& entity) override;
		void OnComponentRemoving(EntityId id, Entity& entity, EntityComponent& component) override;

	private:
		struct ActionSlot final
		{
			uint32_t serial{ 0 };
			int32_t priority{ 0 };
			TResourcePtr<ResAnimClip> clip{ nullptr };
			float time{ 0.0f };
			float rate{ 1.0f };
			bool loop{ false };
		};

		/** entity 1 個ぶんのランタイム状態(コンポーネントには置かない=hot-reload/undo に強い)。 */
		struct PoseState final
		{
			TResourcePtr<ResSkeleton> skeleton{ nullptr };
			float defaultClipTime{ 0.0f };            // AnimationComponent 既定クリップの再生時刻
			std::vector<ActionSlot> actions{};
			uint32_t nextSerial{ 1 };
			// remap キャッシュ(clip×skeleton の組が変わったら再構築)
			const AnimClipData* remapClip{ nullptr };
			const SkeletonData* remapSkeleton{ nullptr };
			std::vector<int32_t> remap{};
			std::unordered_map<uint64_t, int32_t> pathToJoint{}; // socket/palette 引き(skeleton 変更で再構築)
			const SkeletonData* pathSkeleton{ nullptr };
			AnimPose pose{};                          // 評価結果(model まで)
			std::vector<Vector3f> prevJointPositions{};
			bool poseValid{ false };
		};

		void EvaluateState(uint64_t entityRaw, PoseState& state, float deltaSeconds);
		[[nodiscard]] const PoseState* FindState(uint64_t entityRaw) const;

		World& _world;
		ResourceManager& _resources;
		TickFunction _tick{};
		std::unordered_map<uint64_t, PoseState> _states{};
	};
}
