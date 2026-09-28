#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/SkinnedPoseSource.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Entity/EntityHandle.h>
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

	/**
	* World に添付する**アニメーションアスペクト**(WorldPhysicsAttachment と同形。合成ルートが添付)。
	* 実行は 4 段の位相契約(AnimationModel.md §2-4。TickGroup 対応の正本コメント=AnimPlayback.h):
	*  - コマンド適用: Play/Stop/SetRate(Update 位相で呼ばれる想定。ハンドル即返し・適用は Gather)
	*  - Gather: リソース解決+AnimEvalInput 構築(World/ResourceManager 参照はここだけ)
	*  - Evaluate: EvaluateAnimation(純関数。EvalInput → EvalOutput)
	*  - Commit: ポーズ確定・ハンドル状態更新(いずれも PreRender tick 内で直列。Worker 化は計測後)
	* gameplay 面(AnimationController 相当)は Play(entity, AnimPlayRequest) → 世代付きハンドル。
	* priority は最小意味論(現行再生の置換判定のみ)。アクションが無い entity は
	* AnimationComponent の既定クリップを再生する。
	* ポーズは PreRender tick で評価し、描画への受け渡し(palette/bounds)は生 float API
	* (BuildPalette/BuildSweptBounds)で binder(RenderIntegration)が引く=Engine は Renderer を知らない。
	* 制限(v1): ルートモーションは記録済み・未消費(§2-7)。
	* ソケット読みは PreRender 評価後の値=Update 位相から読むと前フレーム値。
	*/
	class ZNENGINE_API WorldAnimationAttachment final
		: public WorldSubsystem, public WorldObserver, public ISkinnedPoseSource
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー

	public:
		WorldAnimationAttachment(World& world, TickScheduler* tickScheduler, ResourceManager& resources);
		~WorldAnimationAttachment();

		WorldAnimationAttachment(const WorldAnimationAttachment&) = delete;
		WorldAnimationAttachment& operator=(const WorldAnimationAttachment&) = delete;

		/** SkinnedMeshComponent を持つ entity を評価対象にする(冪等)。OnEntityReady からも呼ばれる。 */
		void BindEntity(EntityHandle id, Entity& entity);

		/** 全対象を Gather→Evaluate→Commit する(PreRender tick 本体。テストは直接呼べる)。 */
		void EvaluatePoses(float deltaSeconds);

		//--- AnimationController(gameplay 面。§2-3 契約。コマンドは Update 位相で発行・Gather で適用)---

		/**
		* クリップ再生(ハンドル即返し・適用は次の Gather)。priority の意味論は最小(§2 決定):
		* 同一 entity の現行再生より低い priority の Play は無視(無効ハンドルを返す)。
		* 同等以上は置換し、置換された旧ハンドルは stale になる。
		*/
		[[nodiscard]] AnimPlaybackHandle Play(EntityHandle id, const AnimPlayRequest& request);

		/** 停止(fadeOut>0 は現在の混合結果から既定クリップ/bind へのクロスフェード)。stale は no-op。 */
		void Stop(AnimPlaybackHandle handle, float fadeOut = 0.0f);

		/** 再生レート変更(stale は no-op)。 */
		void SetRate(AnimPlaybackHandle handle, float rate);

		/**
		* ブレンドスペースのパラメータ(目標値)を更新する(stale・クリップ再生のハンドルは no-op)。
		* 資産の追従の時定数があれば、評価で滑らかに近づく(Docs/Design/AnimBlendSpace.md §4)。
		*/
		void SetBlendParameter(AnimPlaybackHandle handle, float value);

		/** 評価中の全エンティティの再生の内訳をログへ出す(コンソール anim.dump。AnimBlendSpace.md §7)。 */
		void DumpDebug() const;

		/** ハンドルが生きているか(停止・置換・entity 破棄で false)。 */
		[[nodiscard]] bool IsPlaying(AnimPlaybackHandle handle) const;

		/** 再生状態(stale は playing=false の既定値)。 */
		[[nodiscard]] AnimPlaybackStatus GetStatus(AnimPlaybackHandle handle) const;

		/**
		* 直近の評価(PreRender の Evaluate→Commit)が発火した AnimEventRecord(§3-6 Dispatcher の pull 口)。
		* バッファは次の Evaluate まで有効=フレーム順(Update→PreRender)により、消費側の Update からは
		* 「前フレームのイベント」が見える(ギズモ/物理書き戻しと同じ「評価→確定位相で配送」)。
		* stale ハンドルは空。Evaluator は記録するだけ・直接コールバックしない(§2-6)。
		*/
		[[nodiscard]] Span<const AnimEventRecord> PollEvents(AnimPlaybackHandle handle) const;

		//--- 描画への受け渡し(binder が毎フレーム引く生 float API)---

		/**
		* skin palette(row-major 3x4 × skinJoint 数)を out12PerJoint(12×N float)へ書く。
		* palette = model(pathHash で引いた joint)∘ inverseBind。評価済みポーズが無ければ false
		* (binder は identity のまま=変形なし)。
		*/
		[[nodiscard]] bool BuildPalette(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> inverseBind12,
			float* out12PerJoint) const override;

		/**
		* swept 境界(前∪現ポーズの jointPos ± jointBounds の合成球)。二相オクルージョンが
		* 「prev transform × 現 bounds」で引くための保守化。false = ポーズ無し(呼び側フォールバック)。
		*/
		[[nodiscard]] bool BuildSweptBounds(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> jointBounds,
			Vector3f& outCenter, float& outRadius) const override;

		//--- ソケット(名前指定。model 空間=シーングローバル m。entity transform は identity 契約)---
		[[nodiscard]] bool TryGetSocketTransform(EntityHandle id, uint64_t jointPathHash, AnimTransform& outModel) const;
		[[nodiscard]] int32_t FindJointIndex(EntityHandle id, uint64_t jointPathHash) const;

		//--- WorldObserver ---
		void OnEntityReady(EntityHandle id, Entity& entity) override;
		void OnEntityDestroyed(EntityHandle id, Entity& entity) override;
		void OnComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component) override;

	private:
		/** Play コマンド(適用待ち/適用済み)。key が invalid = アクション無し。 */
		struct ActionState final
		{
			AnimPlaybackKey key{ AnimPlaybackKey::invalid() };
			TResourcePtr<ResAnimClip> clip{ nullptr };
			TResourcePtr<ResAnimBlendSpace> blendSpace{ nullptr }; // 再生源がブレンドスペース(clip と排他)
			float blendParameter{ 0.0f };
			AnimPlaySettings settings{};
			int32_t priority{ 0 };
			bool started{ false }; // Gather が PlaybackState へ適用済みか(clip 解決待ちの間 false)
		};

		/** playback が今どの入力源に束縛されているか(Gather が遷移を判定)。 */
		enum class PoseSource : uint8_t
		{
			None,    // クリップ無し=bind ポーズ
			Action,  // Play コマンド(ハンドル付き)
			Default, // AnimationComponent の既定クリップ
		};

		/** entity 1 個ぶんのランタイム状態(コンポーネントには置かない=hot-reload/undo に強い)。 */
		struct PoseState final
		{
			TResourcePtr<ResSkeleton> skeleton{ nullptr };
			PlaybackState playback{};      // 進行状態(時間・フェード・remap キャッシュ)=純データ
			TResourcePtr<ResAnimClip> boundClip{ nullptr }; // playback が指すクリップの所有(寿命保証)
			TResourcePtr<ResAnimBlendSpace> boundBlendSpace{ nullptr };      // 再生中のブレンドスペース
			std::vector<TResourcePtr<ResAnimClip>> boundBlendClips{};       // そのサンプルのクリップの所有(寿命保証)
			AnimEvalOutput eval{};         // 評価出力バッファ(pose の正本。フレーム間で再利用)
			ActionState action{};
			float defaultClipTime{ 0.0f }; // 既定クリップ再生時刻の退避(アクション中も保持し復帰時に再開)
			PoseSource source{ PoseSource::None };
			float pendingFade{ 0.0f };     // Stop(fadeOut) の持ち越し(次の入力源遷移で消費)
			std::unordered_map<uint64_t, int32_t> pathToJoint{}; // socket/palette 引き(skeleton 変更で再構築)
			const SkeletonData* pathSkeleton{ nullptr };
			std::vector<Vector3f> prevJointPositions{};
			bool poseValid{ false };
		};

		//--- 実行位相の実体(§2-4。現状 PreRender tick 内で直列)---
		/** Gather: リソース解決+コマンド適用+入力構築。World/ResourceManager 参照はここだけ。 */
		[[nodiscard]] bool GatherState(uint64_t entityRaw, PoseState& state, AnimEvalInput& outInput);
		/** Commit: ポーズ確定(pathToJoint 更新・既定クリップ時刻の退避・poseValid)。 */
		void CommitState(PoseState& state);

		/** アクションのハンドルを無効化して外す(置換・Stop・entity 破棄の共通経路)。 */
		void ReleaseAction(PoseState& state);

		/**
		* ブレンドスペースのアクションを始められるか調べ、始められるなら playback へ適用する(資産と全サンプルのクリップが
		* 解決済みのとき)。解決待ちなら false(現行再生を維持 = 遅延適用)。
		*/
		[[nodiscard]] bool TryStartBlendAction(PoseState& state);

		[[nodiscard]] const PoseState* FindState(uint64_t entityRaw) const;

		World& _world;
		ResourceManager& _resources;
		TickFunction _tick{};
		std::unordered_map<uint64_t, PoseState> _states{};
		AnimPlaybackTable _handles{}; // 世代付きハンドル台帳(slot_map 式)
	};
}
