#pragma once
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Animation/SkinnedPoseSource.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Misc/Guid.h>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class IViewportClient;
	class PreviewScene;
	class ResourceManager;

	/** ロード完了時にエディタへ返す document 情報(pose 素材への非所有 view。寿命=表示中)。 */
	struct AnimPreviewDocumentInfo final
	{
		Guid skeletonGuid{};
		Guid clipGuid{};
		uint64_t requestId{ 0 };
		const SkeletonData* skeleton{ nullptr }; // 非 null(ready 時)
		const AnimClipData* clip{ nullptr };     // null = Skeleton ビューア
		Span<const uint64_t> missingTrackHashes{}; // skeleton へ結合できなかったトラック
	};

	/**
	* 権威時刻の変化時にエディタへ返す情報。選択 joint の評価済みポーズ(local=親空間 / model=
	* ルート空間)を同便に載せる — 詳細パネルのリアルタイム表示用。selectedJointPathHash=0 は
	* ポーズ無し(未選択/未解決)で TRS は既定値。
	*/
	struct AnimPreviewTimeInfo final
	{
		float time{ 0.0f };
		bool playing{ false };
		uint64_t selectedJointPathHash{ 0 };
		AnimTransform local{};
		AnimTransform model{};
	};

	/**
	* Skeleton('SKEL')/ AnimClip('ANIM')プレビューのコントローラ。メッシュエンティティは作らず、
	* SampleBindPose / SampleClip → ComposeModelPose の直接評価でボーン(親→子の線+joint 球)を
	* DebugDraw(プレビューシーンのチャネル)へ毎フレーム描く。
	*
	* WorldAnimationAttachment は使わない — あちらは SkinnedMeshComponent 経由で skeleton を解決する
	* (メッシュ無しのボーン再生に合わない)。エディタのシークは絶対時刻操作なので、
	* EvaluateAnimation(deltaSeconds) でなく SampleClip 直接の方が単純で決定的。
	*
	* メッシュ表示(見た目)は ISkinnedPoseSource として供給する: セッションがプレビュー World に
	* SkinnedMesh エンティティを置き(StaticMeshPreviewController 再利用)、binder の
	* UpdateSkinnedFrames がここから palette を引く(entityRaw は見ない=プレビュー World の
	* スキンメッシュは 1 体だけの前提)。
	*/
	class AnimationPreviewController final : public ISkinnedPoseSource
	{
	public:
		AnimationPreviewController(PreviewScene& scene, ResourceManager& resources);

		/** bind pose 表示(Skeleton ビューア)。 */
		void ShowSkeleton(const Guid& skeletonGuid, uint64_t requestId);

		/**
		* クリップ再生表示。skeleton/skinnedMesh はエディタが解決済み(ImportGroupIndex / 明示選択)—
		* AnimClip product は skeleton 参照を持たない(pathHash 疎結合)ため、ここでは解決しない。
		* skinnedMeshGuid 無効 = ボーンのみ(メッシュエンティティはセッション側が管理)。
		*/
		void ShowClip(const Guid& skeletonGuid, const Guid& clipGuid, uint64_t requestId);

		//--- ISkinnedPoseSource(binder の UpdateSkinnedFrames が毎フレーム引く)---
		// 供給先は SetDrivenEntity で照合(それ以外の entity には false=binder が identity へ)。
		// 骨格不一致のメッシュ(skinJoint が 1 本でも解決不能)も false — 部分一致で一部の骨だけ
		// 動く壊れた見た目を出さない(全結合できるメッシュだけ駆動する)。
		[[nodiscard]] bool BuildPalette(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> inverseBind12,
			float* out12PerJoint) const override;
		[[nodiscard]] bool BuildSweptBounds(uint64_t entityRaw,
			Span<const uint64_t> skinJointPathHashes, Span<const float> jointBounds,
			Vector3f& outCenter, float& outRadius) const override;

		/** ポーズ供給の宛先(プレビュー World のメッシュエンティティ)。無効 = 供給しない。 */
		void SetDrivenEntity(const EntityHandle entity) { _drivenEntity = entity; }

		/** 再生状態の宣言的適用(全量)。time は seekSeq が前回適用値と違うときだけ適用(スクラブ)。 */
		void SetPlaybackState(bool playing, bool loop, float rate, float time, uint32_t seekSeq,
			uint64_t selectedJointPathHash);

		/** 片付け(窓プールの型跨ぎ再利用で前回のボーンを残さない)。 */
		void Hide();

		/** 再 cook 反映(同一 guid の再要求=新世代を掴む。カメラは動かさない)。 */
		void Refresh();

		/** 指定アセット(skeleton or clip)を表示中か(再 cook 後のリロード対象判定)。 */
		[[nodiscard]] bool IsShowing(const Guid& guid) const;

		/** 毎フレーム: ロード完了ポーリング → 時間前進 → サンプル → ボーン描画 → FocusOn。 */
		void Update(IViewportClient* client, float deltaSeconds);

		/** ロード完了 document(ready になった直後の 1 回だけ true。送信は subsystem の責務)。 */
		[[nodiscard]] bool ConsumeReadyDocument(AnimPreviewDocumentInfo& outInfo);

		/** 権威時刻の変化(再生中の前進/末端停止/シーク適用/選択 joint 変化)。1 回だけ true。 */
		[[nodiscard]] bool ConsumeTimeChanged(AnimPreviewTimeInfo& outInfo);

		/**
		* ビューポートクリックのボーン選択(CPU レイヒットテスト)。ボーン八面体は線分近似
		* (レイ↔線分距離 ≦ ボーン太さ)、joint は点距離で判定し、カメラに最も近いヒットを選ぶ。
		* ヒット無し = 選択解除(pathHash 0)。結果は ConsumePickedJoint で 1 回だけ取り出せる。
		*/
		void PickJoint(const Vector3f& rayOrigin, const Vector3f& rayDir);

		/** クリック選択の結果(1 回だけ true。outPathHash 0 = 空クリック=選択解除)。 */
		[[nodiscard]] bool ConsumePickedJoint(uint64_t& outPathHash);

	private:
		void ShowInternal(const Guid& skeletonGuid, const Guid& clipGuid, uint64_t requestId, bool refocus);
		[[nodiscard]] bool TryResolve(); // pending → ready(remap/診断の構築)
		void AdvanceTime(float deltaSeconds);
		void DrawBones() const;

		PreviewScene& _scene;
		ResourceManager& _resources;

		Guid _skeletonGuid{};
		Guid _clipGuid{};
		uint64_t _requestId{ 0 };
		bool _loadPending{ false };
		bool _documentReady{ false };   // ConsumeReadyDocument が消費する 1 回フラグ
		bool _refocusOnReady{ true };
		uint32_t _loadStallFrames{ 0 };

		TResourcePtr<ResSkeleton> _skeleton{ nullptr };
		TResourcePtr<ResAnimClip> _clip{ nullptr };
		std::vector<int32_t> _remap{};          // clip joint → skeleton joint(-1 = 欠け)
		std::vector<uint64_t> _missingTracks{}; // 診断(document 返送用)
		std::unordered_map<uint64_t, int32_t> _pathToJoint{}; // palette 構築(skinJoint pathHash → joint)
		EntityHandle _drivenEntity{}; // ポーズ供給の宛先(セッションが毎フレーム設定)

		// BuildPalette の 1 回だけ診断ログ(毎フレーム呼ばれるため)。Show/Hide でリセット。
		static constexpr uint32_t kDriveDiagShape{ 1u << 0 };  // inverseBind 形不整合
		static constexpr uint32_t kDriveDiagGate{ 1u << 1 };   // 骨格不一致(互換ゲート)
		static constexpr uint32_t kDriveDiagDriven{ 1u << 2 }; // 駆動開始(成功の確認)
		mutable uint32_t _driveDiagLogged{ 0 };
		// 直近の BuildPalette(宛先一致)がメッシュを駆動したか。Update のボーン表示ゲート
		//(駆動できないメッシュ = bind pose 静止のときはボーンを出す)。Show/Hide でリセット。
		mutable bool _meshDriven{ false };

		// 再生状態(宣言的適用)。時刻の権威はここ。
		bool _playing{ false };
		bool _loop{ true };
		float _rate{ 1.0f };
		float _time{ 0.0f };
		uint32_t _appliedSeekSeq{ 0 };
		uint64_t _selectedJoint{ 0 };
		bool _timeDirty{ false };

		// ビューポートクリック選択(subsystem がエディタへ返送)。
		uint64_t _pickedJoint{ 0 };
		bool _pickedDirty{ false };

		AnimPose _pose{};      // フレーム間で再利用(毎フレーム確保しない)
		float _jointRadius{ 0.01f }; // bind pose の大きさから決める joint 球の半径
	};
}
