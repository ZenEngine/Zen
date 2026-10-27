#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimGroundProbe.h>
#include <ZnEngine/Animation/AnimIk.h>
#include <ZnEngine/Animation/AnimLayers.h>
#include <ZnEngine/Animation/SkinnedPoseSource.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldBindingSubsystem.h> // 基底(結線層の共通契約。ComponentBinding.md §4)
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <array>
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
	* レイヤーと IK(Docs/Design/AnimationLayersIk.md): Evaluate の後に slot 1..3 のレイヤーを重ね、IK Gather
	* (接地レイ・ワールド目標の変換)→ EvaluateIk(純関数)を挟んでから Commit する。
	* 制限(v1): ルートモーションは記録済み・未消費(§2-7)。
	* ソケット読みは PreRender 評価後の値=Update 位相から読むと前フレーム値。
	*/
	class ZNENGINE_API WorldAnimationAttachment final
		: public WorldBindingSubsystem, public ISkinnedPoseSource
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー

	public:
		WorldAnimationAttachment(World& world, TickScheduler* tickScheduler, ResourceManager& resources);
		~WorldAnimationAttachment() override;

		WorldAnimationAttachment(const WorldAnimationAttachment&) = delete;
		WorldAnimationAttachment& operator=(const WorldAnimationAttachment&) = delete;

		/**
		* 全対象を Gather→Evaluate→Commit する(PreRender tick 本体。テストは直接呼べる)。
		* 先頭が結線の同期点(<see cref="WorldBindingSubsystem::ProcessBindRequests"/>): Ready / Ready 後の Added で積まれた
		* SkinnedMeshComponent の Entity をここで評価対象にする。コマンド(Play / PlayLayer / IK の Set)は対象が未結線なら
		* その場で同期点を通す(同じフレームの spawn → Play を通す。Bind は状態の器を置くだけで安い)。
		*/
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

		/**
		* レイヤーの再生(AnimationLayersIk.md §2-4)。ハンドルはベースの Play と同じ台帳 = Stop / SetRate /
		* SetBlendParameter / GetStatus / PollEvents が共通に効く。priority は同じ slot の今の再生とだけ比べる。
		* 無効ハンドル: slot が範囲外・再生源がちょうど 1 つでない・Additive でブレンドスペース・低い priority。
		*/
		[[nodiscard]] AnimPlaybackHandle PlayLayer(EntityHandle id, const AnimLayerRequest& request);

		//--- IK(AnimationLayersIk.md §2-3。entity 単位の持続する指示。毎フレーム Set してよい = 値を置くだけ)---

		/** 2 ボーン IK の目標(slot ごと。重みは blendTime で追従)。範囲外の slot・endJoint 0 は無視。 */
		void SetTwoBoneIk(EntityHandle id, const AnimTwoBoneIkRequest& request);
		/** 2 ボーン IK を外す(重みを blendOut 秒で 0 へ。0 に着いたら捨てる)。 */
		void ClearTwoBoneIk(EntityHandle id, uint32_t slot, float blendOut = 0.0f);
		void SetLookAt(EntityHandle id, const AnimLookAtRequest& request);
		void ClearLookAt(EntityHandle id, float blendOut = 0.0f);
		void SetFootIk(EntityHandle id, const AnimFootIkSettings& settings);
		void ClearFootIk(EntityHandle id, float blendOut = 0.0f);

		/**
		* Foot IK の接地レイの口(非所有。null = 無し = Foot IK を掛けない)。物理を持つ側が Initialize で差し込み、
		* Deinitialize で外す(AnimationLayersIk.md §2-9)。
		*/
		void SetGroundProbe(const IAnimGroundProbe* probe) noexcept { _groundProbe = probe; }
		[[nodiscard]] const IAnimGroundProbe* GroundProbe() const noexcept { return _groundProbe; }

		/** 直近の評価の Foot IK の結果(デバッグ・テスト用)。Foot IK が掛かっていなければ false。 */
		[[nodiscard]] bool TryGetFootIkDebug(EntityHandle id, AnimFootIkDebug& outDebug) const;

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

	protected:
		//--- 結線層の契約(WorldBindingSubsystem。ComponentBinding.md §4.5)---
		/** SkinnedMeshComponent(評価の器の条件)と AnimationComponent(既定クリップ)。 */
		[[nodiscard]] bool IsRelevant(const EntityComponent& component) const override;
		/** SkinnedMeshComponent があれば PoseState を置く(既にあれば**保つ** = 再生中のハンドル・時刻・レイヤー・IK は失わない)。無ければ NotNeeded。 */
		[[nodiscard]] BindResult Bind(EntityHandle id, Entity& entity) override;
		/** PoseState を捨てる(ハンドルは stale)。 */
		void Unbind(EntityHandle id) override;
		/** SkinnedMeshComponent が外れたら全部(true)。AnimationComponent は Gather が毎回読むので器は保つ(false)。 */
		bool UnbindComponent(EntityHandle id, Entity& entity, EntityComponent& component) override;
		/** 結線時に写す値が無い(メッシュ・スケルトン・既定クリップは Gather が毎回正本から引く)= None。 */
		[[nodiscard]] ChangeAction OnBoundEntityChanged(EntityHandle id, Entity& entity, const EntityChangeRecord& change) override;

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

		/**
		* レイヤーの slot 1 つ(AnimationLayersIk.md §2-4)。action = 適用待ち/適用済みの要求(ハンドル付き)。
		* 再生中のインスタンス(playback・マスク・モード・重み)は action の開始時に要求から写す。
		* 遷移 = 置き換え・Stop の瞬間の「slot を通した後の出力」の snapshot からのフェード。
		*/
		struct LayerSlot final
		{
			ActionState action{};
			AnimLayerMode pendingMode{ AnimLayerMode::Override }; // action の要求(開始時にインスタンスへ写す)
			float pendingWeight{ 1.0f };
			std::array<AnimBoneMaskEntry, kMaxAnimBoneMaskEntries> pendingMask{};
			uint32_t pendingMaskCount{ 0 };
			float pendingPlayFade{ 0.0f }; // 開始時の遷移の秒数(要求の play.fade)
			bool pendingStop{ false };  // Stop(fadeOut) の持ち越し(次の Gather で snapshot を取ってインスタンスを捨てる)
			float pendingStopFade{ 0.0f };

			// 再生中のインスタンス
			bool playing{ false };
			AnimLayerMode mode{ AnimLayerMode::Override };
			float weight{ 1.0f };
			std::array<AnimBoneMaskEntry, kMaxAnimBoneMaskEntries> mask{};
			uint32_t maskCount{ 0 };
			std::vector<float> maskWeights{};
			const SkeletonData* maskSkeleton{ nullptr };
			bool maskWarned{ false };
			PlaybackState playback{};
			TResourcePtr<ResAnimClip> boundClip{ nullptr };
			TResourcePtr<ResAnimBlendSpace> boundBlendSpace{ nullptr };
			std::vector<TResourcePtr<ResAnimClip>> boundBlendClips{};
			AnimEvalOutput eval{};
			AnimPose reference{}; // Additive の参照(クリップのフレーム 0)
			const AnimClipData* referenceClip{ nullptr };
			const SkeletonData* referenceSkeleton{ nullptr };

			// 遷移
			float fadeDuration{ 0.0f };
			float fadeElapsed{ 0.0f };
			bool rampFromEmpty{ false }; // 空の slot への Play = 重みを 0 から上げる(snapshot 無し)
			bool hasSnapshot{ false };
			AnimPose snapshot{};
			std::vector<uint8_t> snapshotAffected{};
			const SkeletonData* snapshotSkeleton{ nullptr }; // 違うスケルトンでは使わない(joint 番号が変わりうる)

			// 直近の評価の slot の出力(次の遷移の snapshot 元)
			AnimPose lastOutput{};
			std::vector<uint8_t> lastAffected{};
			const SkeletonData* lastSkeleton{ nullptr };
			bool lastValid{ false };
			std::vector<float> rampedMask{}; // 評価の作業領域(立ち上がりを掛けたマスク。フレーム間で再利用)
		};

		/** IK の要求の重み(目標へ線形に追従。active = 状態を持っている)。 */
		struct IkWeight final
		{
			float current{ 0.0f };
			float target{ 0.0f };
			float speed{ 0.0f }; // 1 秒あたり(0 以下 = 即時)
			float lastBlendTime{ -1.0f }; // 直近の Set / Clear の秒数(同じ要求の再送を見分ける)
			bool active{ false };

			void Set(float targetWeight, float blendTime);
			void Clear(float blendOut);
			/** 進める。0 に着いて目標も 0 なら active を落として true(= 状態を捨てる合図)。 */
			bool Advance(float deltaSeconds);
		};

		struct TwoBoneIkState final
		{
			AnimTwoBoneIkRequest request{};
			IkWeight weight{};
			bool warned{ false };
		};

		struct LookAtState final
		{
			AnimLookAtRequest request{};
			IkWeight weight{};
			bool warned{ false };
		};

		struct FootIkState final
		{
			AnimFootIkSettings settings{};
			IkWeight weight{};
			AnimFootIkState smoothing{};
			AnimFootIkDebug debug{};
			bool debugValid{ false };
			bool warnedJoints{ false };
			bool warnedProbe{ false };
			std::array<AnimFootIkGroundSample, kMaxAnimFootIkLegs> ground{};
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
			std::array<LayerSlot, kMaxAnimLayers> layers{}; // slot 1..kMaxAnimLayers(配列の添字 = slot − 1)
			std::array<TwoBoneIkState, kMaxAnimTwoBoneIks> twoBoneIk{};
			LookAtState lookAt{};
			FootIkState footIk{};
		};

		//--- 実行位相の実体(§2-4。現状 PreRender tick 内で直列)---
		/** Gather: リソース解決+コマンド適用+入力構築。World/ResourceManager 参照はここだけ。 */
		[[nodiscard]] bool GatherState(uint64_t entityRaw, PoseState& state, AnimEvalInput& outInput);
		/** レイヤーのコマンド適用(Stop の snapshot・新しい再生の開始。Gather の一部)。 */
		void GatherLayers(PoseState& state);
		/** レイヤーを重ねる(Evaluate の一部。state だけを触る = World/RM 非参照)。base の pose を書き換える。 */
		static void EvaluateLayers(PoseState& state, const SkeletonData& skeleton, float deltaSeconds);
		/**
		* IK Gather(AnimationLayersIk.md §2-2): 重みを進め、joint を解決し、ワールド目標を model へ写し、接地レイを撃つ。
		* 掛ける IK が無ければ false。
		*/
		[[nodiscard]] bool GatherIk(uint64_t entityRaw, PoseState& state, float deltaSeconds, AnimIkEvalInput& outInput);
		/** 鎖が不正で掛けなかった IK を要求ごとに 1 回 warning する(黙って掛けないままにしない)。 */
		void ReportIkResult(uint64_t entityRaw, PoseState& state, const AnimIkEvalResult& result);
		/** Commit: ポーズ確定(pathToJoint 更新・既定クリップ時刻の退避・poseValid)。 */
		void CommitState(PoseState& state);

		/** アクションのハンドルを無効化して外す(置換・Stop・entity 破棄の共通経路)。 */
		void ReleaseAction(ActionState& action);
		/** ベースと全レイヤーのハンドルを無効化する(entity 破棄・コンポーネント除去)。 */
		void ReleaseAllActions(PoseState& state);

		/** ハンドル → (state, action, slot)。slot 0 = ベース、1..kMaxAnimLayers = レイヤー。stale は null。 */
		[[nodiscard]] ActionState* FindAction(AnimPlaybackHandle handle, PoseState*& outState, uint32_t& outSlot);
		[[nodiscard]] const ActionState* FindAction(AnimPlaybackHandle handle, const PoseState*& outState, uint32_t& outSlot) const;

		/**
		* ブレンドスペースのアクションを始められるか調べ、始められるなら playback へ適用する(資産と全サンプルのクリップが
		* 解決済みのとき)。解決待ちなら false(現行再生を維持 = 遅延適用)。
		*/
		[[nodiscard]] bool TryStartBlendAction(ActionState& action, PlaybackState& playback, const AnimPlaySettings& settings,
			TResourcePtr<ResAnimClip>& boundClip, TResourcePtr<ResAnimBlendSpace>& boundBlendSpace,
			std::vector<TResourcePtr<ResAnimClip>>& boundBlendClips);

		[[nodiscard]] const PoseState* FindState(uint64_t entityRaw) const;
		/**
		* コマンド(Play / PlayLayer / IK の Set)の対象の状態。未結線なら同期点をその場で通してから引き直す
		* (同じフレームの spawn → Play を通す。Ready 前・SkinnedMesh 無しなら null)。
		*/
		[[nodiscard]] PoseState* FindStateForCommand(EntityHandle id);

		World& _world;
		ResourceManager& _resources;
		TickFunction _tick{};
		std::unordered_map<uint64_t, PoseState> _states{};
		AnimPlaybackTable _handles{}; // 世代付きハンドル台帳(slot_map 式)
		const IAnimGroundProbe* _groundProbe{ nullptr }; // 非所有(物理側が差し込む)
	};
}
