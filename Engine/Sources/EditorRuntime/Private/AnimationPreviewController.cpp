#include "AnimationPreviewController.h"
#include "PreviewCameraFit.h"

#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnMeshCook/SkinnedMesh.h> // SkeletonData / AnimClipData(cooked CPU payload)

#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/IViewportClient.h>

#include <ZnRenderCore/DebugDraw.h>

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogAnimPreviewController, Info, All);

		// ロード停滞の警告しきい値(StaticMeshPreviewController と同じ ≈10 秒・1 回だけ警告)。
		constexpr uint32_t kLoadStallWarnFrames{ 600 };

		// ボーン表示色。depthTest なし(メッシュ表示(将来)でも骨が透けて見える X-ray 表示)。
		const LinearColor kBoneColor{ 1.0f, 0.75f, 0.2f, 1.0f };
		const LinearColor kJointColor{ 1.0f, 0.9f, 0.5f, 1.0f };
		const LinearColor kSelectedColor{ 0.25f, 0.85f, 1.0f, 1.0f };
	}

	AnimationPreviewController::AnimationPreviewController(PreviewScene& scene, ResourceManager& resources)
		: _scene{ scene }
		, _resources{ resources }
	{
	}

	void AnimationPreviewController::ShowSkeleton(const Guid& skeletonGuid, const uint64_t requestId)
	{
		ShowInternal(skeletonGuid, Guid{}, requestId, /*refocus*/ true);
	}

	void AnimationPreviewController::ShowClip(const Guid& skeletonGuid, const Guid& clipGuid,
		const uint64_t requestId)
	{
		ShowInternal(skeletonGuid, clipGuid, requestId, /*refocus*/ true);
	}

	void AnimationPreviewController::ShowInternal(const Guid& skeletonGuid, const Guid& clipGuid,
		const uint64_t requestId, const bool refocus)
	{
		_skeletonGuid = skeletonGuid;
		_clipGuid = clipGuid;
		_requestId = requestId;
		_loadPending = true;
		_documentReady = false;
		_refocusOnReady = refocus;
		_loadStallFrames = 0;
		_skeleton = TResourcePtr<ResSkeleton>{ nullptr };
		_clip = TResourcePtr<ResAnimClip>{ nullptr };
		_remap.clear();
		_missingTracks.clear();
		_pathToJoint.clear();
		_driveDiagLogged = 0;
		_meshDriven = false;
		_time = 0.0f;
		_playing = false; // 再生開始はエディタの状態メッセージ(宣言的)が指示する
		_timeDirty = true;

		// ルート要求(Anim open 境界)。Clip は Skeleton 参照を持たない設計なので独立した 2 ルート。
		// 完了は Update のポーリング。パス後着は登録時の自動再キューで回復。
		const ResourceId skeletonId{ skeletonGuid };
		_resources.RequestRoots(Span<const ResourceId>{ &skeletonId, 1 });
		if (clipGuid.IsValid())
		{
			const ResourceId clipId{ clipGuid };
			_resources.RequestRoots(Span<const ResourceId>{ &clipId, 1 });
		}
	}

	void AnimationPreviewController::SetPlaybackState(const bool playing, const bool loop, const float rate,
		const float time, const uint32_t seekSeq, const uint64_t selectedJointPathHash)
	{
		_playing = playing;
		_loop = loop;
		_rate = rate;
		if (_selectedJoint != selectedJointPathHash)
		{
			_selectedJoint = selectedJointPathHash;
			_timeDirty = true; // 停止中でも選択 joint のポーズを返送する(時刻便に同乗)
		}
		// シークは seq の変化でだけ適用する — 状態の全量再送(再接続等)が再生位置を巻き戻さない。
		if (seekSeq != 0 && seekSeq != _appliedSeekSeq)
		{
			_appliedSeekSeq = seekSeq;
			_time = time;
			_timeDirty = true;
		}
	}

	void AnimationPreviewController::Hide()
	{
		_skeletonGuid = Guid{};
		_clipGuid = Guid{};
		_loadPending = false;
		_documentReady = false;
		_skeleton = TResourcePtr<ResSkeleton>{ nullptr };
		_clip = TResourcePtr<ResAnimClip>{ nullptr };
		_remap.clear();
		_missingTracks.clear();
		_pathToJoint.clear();
		_driveDiagLogged = 0;
		_meshDriven = false;
		_playing = false;
	}

	bool AnimationPreviewController::BuildPalette(const uint64_t entityRaw,
		const Span<const uint64_t> skinJointPathHashes, const Span<const float> inverseBind12,
		float* const out12PerJoint) const
	{
		// 「実際にメッシュを駆動しているか」を Update のボーン表示判定へ渡す(宛先一致の呼び出しだけが更新する)。
		if (!(_drivenEntity == EntityHandle{}) && entityRaw == _drivenEntity.raw)
		{
			_meshDriven = false;
		}
		// 宛先照合: セッションが指した表示メッシュのエンティティ以外には供給しない
		// (「プレビューのスキンメッシュは 1 体」を暗黙契約にしない)。
		// ポーズ未確定(未表示/ロード中)も false = binder が identity(bind pose)へ戻す。
		if (_drivenEntity == EntityHandle{} || entityRaw != _drivenEntity.raw
			|| !_skeleton || _pose.model.empty()
			|| inverseBind12.size() != skinJointPathHashes.size() * 12)
		{
			// 診断(1 回だけ): 宛先とポーズは揃っているのに inverseBind の形が合わない = cook 側の
			// 契約違反。ロード中/未表示の false は正常系なのでログしない。
			if ((_driveDiagLogged & kDriveDiagShape) == 0
				&& !(_drivenEntity == EntityHandle{}) && entityRaw == _drivenEntity.raw
				&& _skeleton && !_pose.model.empty())
			{
				_driveDiagLogged |= kDriveDiagShape;
				ZEN_LOG(LogAnimPreviewController, Warning,
					u8"メッシュ駆動不可: inverseBind サイズ不整合 (skinJoints={Joints} inverseBind={Floats})",
					static_cast<uint64_t>(skinJointPathHashes.size()),
					static_cast<uint64_t>(inverseBind12.size()));
			}
			return false;
		}
		// 互換ゲート: skinJoint が 1 本でも skeleton に結合できなければ駆動しない(全 identity)。
		// 部分一致で一部の骨だけ動く壊れた見た目を出さない — 別骨格メッシュの誤マッチは
		// bind pose のまま静止する(安全側)。
		{
			size_t missing{ 0 };
			uint64_t firstMissing{ 0 };
			for (const uint64_t pathHash : skinJointPathHashes)
			{
				if (!_pathToJoint.contains(pathHash))
				{
					if (missing == 0)
					{
						firstMissing = pathHash;
					}
					++missing;
				}
			}
			if (missing > 0)
			{
				if ((_driveDiagLogged & kDriveDiagGate) == 0)
				{
					_driveDiagLogged |= kDriveDiagGate;
					ZEN_LOG(LogAnimPreviewController, Warning,
						u8"メッシュ駆動不可: skinJoint {Missing}/{Total} 本が skeleton に結合できない"
						u8"(skeleton joints={SkeletonJoints} 最初の欠け pathHash={FirstMissing})"
						u8" — 骨格不一致のため bind pose のまま",
						static_cast<uint64_t>(missing), static_cast<uint64_t>(skinJointPathHashes.size()),
						static_cast<uint64_t>(_pathToJoint.size()), firstMissing);
				}
				return false;
			}
		}
		if ((_driveDiagLogged & kDriveDiagDriven) == 0)
		{
			_driveDiagLogged |= kDriveDiagDriven;
			ZEN_LOG(LogAnimPreviewController, Info,
				u8"メッシュ駆動開始 (skinJoints={Joints} skeleton joints={SkeletonJoints})",
				static_cast<uint64_t>(skinJointPathHashes.size()),
				static_cast<uint64_t>(_pathToJoint.size()));
		}
		for (size_t skinJoint = 0; skinJoint < skinJointPathHashes.size(); ++skinJoint)
		{
			float* const out{ out12PerJoint + skinJoint * 12 };
			const auto jointIt{ _pathToJoint.find(skinJointPathHashes[skinJoint]) };
			if (jointIt == _pathToJoint.end() || static_cast<size_t>(jointIt->second) >= _pose.model.size())
			{
				return false; // 互換ゲート通過後は到達しない(防御)
			}
			float model[12]{};
			ModelTransformToMatrix3x4(_pose.model[static_cast<size_t>(jointIt->second)], model);
			MulMatrix3x4(model, inverseBind12.data() + skinJoint * 12, out);
		}
		_meshDriven = true;
		return true;
	}

	bool AnimationPreviewController::BuildSweptBounds(const uint64_t entityRaw,
		const Span<const uint64_t> skinJointPathHashes, const Span<const float> jointBounds,
		Vector3f& outCenter, float& outRadius) const
	{
		// dst 量子化窓の追従(SetFrameBounds)に使う現ポーズ境界。cook の量子化 AABB は自 FBX の
		// クリップしか sweep していない — プレビューの別 FBX クリップで root が動くと AABB 外で
		// clamp(メッシュが境界面に張り付く)になるため、ここで実ポーズから境界を返す。
		// 供給条件は BuildPalette と同一(全結合できるメッシュだけ)— 駆動しないメッシュに
		// ポーズ由来の窓を張ると identity 出力(bind pose)が窓外に出得る。
		if (_drivenEntity == EntityHandle{} || entityRaw != _drivenEntity.raw
			|| !_skeleton || _pose.model.empty()
			|| jointBounds.size() != skinJointPathHashes.size())
		{
			return false;
		}
		float minX{ FLT_MAX };
		float minY{ FLT_MAX };
		float minZ{ FLT_MAX };
		float maxX{ -FLT_MAX };
		float maxY{ -FLT_MAX };
		float maxZ{ -FLT_MAX };
		for (size_t skinJoint = 0; skinJoint < skinJointPathHashes.size(); ++skinJoint)
		{
			const auto jointIt{ _pathToJoint.find(skinJointPathHashes[skinJoint]) };
			if (jointIt == _pathToJoint.end()
				|| static_cast<size_t>(jointIt->second) >= _pose.model.size())
			{
				return false; // BuildPalette の互換ゲートと同じ全結合条件
			}
			const auto& model{ _pose.model[static_cast<size_t>(jointIt->second)] };
			const float r{ jointBounds[skinJoint] * (model.scale > 1.0f ? model.scale : 1.0f) };
			minX = (std::min)(minX, model.translation.GetX() - r);
			minY = (std::min)(minY, model.translation.GetY() - r);
			minZ = (std::min)(minZ, model.translation.GetZ() - r);
			maxX = (std::max)(maxX, model.translation.GetX() + r);
			maxY = (std::max)(maxY, model.translation.GetY() + r);
			maxZ = (std::max)(maxZ, model.translation.GetZ() + r);
		}
		if (minX > maxX)
		{
			return false;
		}
		outCenter = Vector3f{ (minX + maxX) * 0.5f, (minY + maxY) * 0.5f, (minZ + maxZ) * 0.5f };
		const Vector3f extent{ maxX - outCenter.GetX(), maxY - outCenter.GetY(), maxZ - outCenter.GetZ() };
		outRadius = std::sqrt(extent.GetX() * extent.GetX()
			+ extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ());
		return outRadius > 0.0f;
	}

	void AnimationPreviewController::Refresh()
	{
		if (_skeletonGuid.IsValid())
		{
			// 同一 guid の再要求 = 未解決へ戻して新世代を掴む(cook 後は先頭から)。カメラは動かさない。
			// (初回フレーミングが未消費なら引き継ぐ。Open 直後の cooked パス登録で潰さない)
			ShowInternal(_skeletonGuid, _clipGuid, _requestId + 1, /*refocus*/ _refocusOnReady);
		}
	}

	bool AnimationPreviewController::IsShowing(const Guid& guid) const
	{
		return guid.IsValid() && (guid == _skeletonGuid || guid == _clipGuid);
	}

	bool AnimationPreviewController::TryResolve()
	{
		const TResourcePtr<ResSkeleton> skeleton{
			_resources.TryGet<ResSkeleton>(ResourceId{ _skeletonGuid }) };
		if (!skeleton || skeleton->Skeleton() == nullptr)
		{
			return false;
		}
		TResourcePtr<ResAnimClip> clip{ nullptr };
		if (_clipGuid.IsValid())
		{
			clip = _resources.TryGet<ResAnimClip>(ResourceId{ _clipGuid });
			if (!clip || clip->Clip() == nullptr)
			{
				return false;
			}
		}
		_skeleton = skeleton;
		_clip = clip;

		// palette 構築用の pathHash → joint 索引(メッシュ表示。skinJoint 集合はメッシュ側が持つ)。
		_pathToJoint.clear();
		for (size_t j = 0; j < _skeleton->Skeleton()->joints.size(); ++j)
		{
			_pathToJoint.emplace(_skeleton->Skeleton()->joints[j].pathHash, static_cast<int32_t>(j));
		}

		// remap(pathHash 結合)+診断。欠けトラック = skeleton に対応 joint が無いトラック。
		_remap.clear();
		_missingTracks.clear();
		if (_clip)
		{
			const AnimClipData& clipData{ *_clip->Clip() };
			_remap = BuildClipRemap(clipData, *_skeleton->Skeleton());
			for (size_t i{ 0 }; i < _remap.size(); ++i)
			{
				if (_remap[i] < 0)
				{
					_missingTracks.push_back(clipData.jointPathHashes[i]);
				}
			}
		}

		// joint 球の半径 = bind pose の広がりから決める(小さすぎ/大きすぎを防ぐクランプ)。
		SampleBindPose(*_skeleton->Skeleton(), _pose);
		ComposeModelPose(*_skeleton->Skeleton(), _pose);
		Vector3f boundsMin{ 0.0f, 0.0f, 0.0f };
		Vector3f boundsMax{ 0.0f, 0.0f, 0.0f };
		for (size_t i{ 0 }; i < _pose.model.size(); ++i)
		{
			const Vector3f& p{ _pose.model[i].translation };
			if (i == 0)
			{
				boundsMin = boundsMax = p;
				continue;
			}
			boundsMin = Vector3f{ (std::min)(boundsMin.GetX(), p.GetX()),
				(std::min)(boundsMin.GetY(), p.GetY()), (std::min)(boundsMin.GetZ(), p.GetZ()) };
			boundsMax = Vector3f{ (std::max)(boundsMax.GetX(), p.GetX()),
				(std::max)(boundsMax.GetY(), p.GetY()), (std::max)(boundsMax.GetZ(), p.GetZ()) };
		}
		const float diagX{ boundsMax.GetX() - boundsMin.GetX() };
		const float diagY{ boundsMax.GetY() - boundsMin.GetY() };
		const float diagZ{ boundsMax.GetZ() - boundsMin.GetZ() };
		const float diagonal{ std::sqrt(diagX * diagX + diagY * diagY + diagZ * diagZ) };
		_jointRadius = std::clamp(diagonal * 0.008f, 0.002f, 0.05f);

		_documentReady = true;
		_loadPending = false;
		_loadStallFrames = 0;
		ZEN_LOG(LogAnimPreviewController, Info,
			u8"アニメプレビュー: Ready(joints={Joints} clip={HasClip} 欠けトラック={Missing})",
			_pose.model.size(), _clip ? 1 : 0, _missingTracks.size());
		return true;
	}

	void AnimationPreviewController::AdvanceTime(const float deltaSeconds)
	{
		if (!_playing || !_clip)
		{
			return;
		}
		const AnimClipData& clipData{ *_clip->Clip() };
		if (clipData.duration <= 0.0f)
		{
			return;
		}
		_time += deltaSeconds * _rate;
		if (_loop)
		{
			// [0, duration) へ折り返す(負レートも含む)。
			_time = std::fmod(_time, clipData.duration);
			if (_time < 0.0f)
			{
				_time += clipData.duration;
			}
		}
		else if (_rate >= 0.0f && _time >= clipData.duration)
		{
			_time = clipData.duration;
			_playing = false; // 末端で停止(エディタへは time msg の playing=0 で伝わる)
		}
		else if (_rate < 0.0f && _time <= 0.0f)
		{
			_time = 0.0f;
			_playing = false;
		}
		_timeDirty = true;
	}

	void AnimationPreviewController::Update(IViewportClient* client, const float deltaSeconds)
	{
		if (!_skeletonGuid.IsValid())
		{
			return;
		}
		if (_loadPending)
		{
			if (!TryResolve())
			{
				// パス登録後着・依存失敗の再試行は ResourceManager がイベント駆動で行う(登録時の
				// 自動再キュー+Ready 昇格の連鎖回復)。ここは解決を待つだけでよい。
				if (++_loadStallFrames == kLoadStallWarnFrames)
				{
					ZEN_LOG(LogAnimPreviewController, Warning,
						u8"アニメプレビュー: skeleton {SkelLow:x}-{SkelHigh:x} / clip {ClipLow:x}-{ClipHigh:x} "
						u8"が解決しません(パス未登録 or ロード失敗)。リトライは継続します",
						_skeletonGuid.low, _skeletonGuid.high, _clipGuid.low, _clipGuid.high);
				}
				return;
			}

			// Ready フレーム: bind pose の広がりへ FocusOn(骨格はメッシュ bounds を持たないため自前計算)。
			if (client != nullptr && _refocusOnReady && !_pose.model.empty())
			{
				Vector3f boundsMin{ _pose.model[0].translation };
				Vector3f boundsMax{ _pose.model[0].translation };
				for (const AnimTransform& model : _pose.model)
				{
					const Vector3f& p{ model.translation };
					boundsMin = Vector3f{ (std::min)(boundsMin.GetX(), p.GetX()),
						(std::min)(boundsMin.GetY(), p.GetY()), (std::min)(boundsMin.GetZ(), p.GetZ()) };
					boundsMax = Vector3f{ (std::max)(boundsMax.GetX(), p.GetX()),
						(std::max)(boundsMax.GetY(), p.GetY()), (std::max)(boundsMax.GetZ(), p.GetZ()) };
				}
				const Vector3f center{
					(boundsMin.GetX() + boundsMax.GetX()) * 0.5f,
					(boundsMin.GetY() + boundsMax.GetY()) * 0.5f,
					(boundsMin.GetZ() + boundsMax.GetZ()) * 0.5f };
				const float distance{ ComputePreviewFitDistance(
					client->Camera(), boundsMin, boundsMax, 1.2f) };
				client->FocusOn(center, distance);
				_refocusOnReady = false; // 初回フレーミングは消費済み(以降の Refresh はカメラを動かさない)
			}
		}
		if (!_skeleton)
		{
			return;
		}

		AdvanceTime(deltaSeconds);

		// サンプル(クリップ再生 or bind pose)→ model 合成 → ボーン描画。
		const SkeletonData& skeleton{ *_skeleton->Skeleton() };
		if (_clip)
		{
			const AnimClipData& clipData{ *_clip->Clip() };
			SampleClip(clipData, skeleton, _remap, MakeFrameTime(clipData, _time, _loop), _pose);
		}
		else
		{
			SampleBindPose(skeleton, _pose);
		}
		ComposeModelPose(skeleton, _pose);
		// AnimClip ビューアでメッシュが**実際に駆動されている**ときはボーンを描かない(メッシュのみの見た目)。
		// Skeleton ビューアと、メッシュ未指定/未解決/骨格不一致で駆動できないクリップは従来どおりボーン表示
		//(駆動できないメッシュは bind pose で静止するので、ボーンが無いと「再生されない」ように見える)。
		// _meshDriven は前フレームの BuildPalette(描画側 UpdateSkinnedFrames)の結果=1 フレーム遅れ。
		if (!_clipGuid.IsValid() || _drivenEntity == EntityHandle{} || !_meshDriven)
		{
			DrawBones();
		}
	}

	namespace
	{
		/**
		* 八面体ボーン(DCC/エンジンで一般的なボーン表示)を線分で描く。
		* head(親 joint)→ tail(子 joint)。head 寄り(長さの 15%)に 4 点の「腰」を置き、
		* head→腰 4 本・腰→tail 4 本・腰リング 4 本の 12 エッジ。太さはボーン長に比例(クランプ)。
		*/
		void DrawOctahedralBone(const Vector3f& head, const Vector3f& tail, const LinearColor& color)
		{
			const Vector3f axis{ tail - head };
			const float length{ axis.Length() };
			if (length <= 1.0e-5f)
			{
				return; // 零長ボーン(同位置 joint)は描かない
			}
			const Vector3f dir{ axis * (1.0f / length) };
			// 軸に最も直交する基準ベクトルから側/上ベクトルを作る(縮退しない選び方)。
			const Vector3f reference{ std::abs(dir.GetY()) < 0.99f
				? Vector3f{ 0.0f, 1.0f, 0.0f }
				: Vector3f{ 1.0f, 0.0f, 0.0f } };
			const Vector3f side{ Vector3f::Cross(dir, reference).NormalizedUnsafe() };
			const Vector3f up{ Vector3f::Cross(side, dir) }; // 双方単位・直交なので正規化不要

			const float radius{ std::clamp(length * 0.08f, 0.003f, 0.06f) };
			const Vector3f waistCenter{ head + dir * (length * 0.15f) };
			const Vector3f waist[4]{
				waistCenter + side * radius,
				waistCenter + up * radius,
				waistCenter - side * radius,
				waistCenter - up * radius,
			};
			for (int i{ 0 }; i < 4; ++i)
			{
				DebugDraw::Line(head, waist[i], color, 0.0f, /*depthTest*/ false);
				DebugDraw::Line(waist[i], tail, color, 0.0f, /*depthTest*/ false);
				DebugDraw::Line(waist[i], waist[(i + 1) % 4], color, 0.0f, /*depthTest*/ false);
			}
		}
	}

	void AnimationPreviewController::DrawBones() const
	{
		const SkeletonData& skeleton{ *_skeleton->Skeleton() };
		// チャネル=プレビューの RenderScene(メインビューへ線が漏れない。DrawCollision と同じ流儀)。
		const DebugDrawChannelScope channelScope{
			reinterpret_cast<uint64_t>(&_scene.RenderAttachment().Scene()) };
		for (size_t i{ 0 }; i < skeleton.joints.size() && i < _pose.model.size(); ++i)
		{
			const bool selected{ _selectedJoint != 0 && skeleton.joints[i].pathHash == _selectedJoint };
			const Vector3f& position{ _pose.model[i].translation };
			const int32_t parent{ skeleton.joints[i].parentIndex };
			if (parent >= 0)
			{
				// ボーン = 親 joint → この joint の八面体(選択 joint は自分へ入るボーンを強調)。
				DrawOctahedralBone(_pose.model[static_cast<size_t>(parent)].translation, position,
					selected ? kSelectedColor : kBoneColor);
			}
			else
			{
				// ルート joint はボーンを持たない — 位置が分かるよう小さな 3 軸クロスを描く。
				const float r{ _jointRadius * 1.5f };
				const Vector3f x{ r, 0.0f, 0.0f };
				const Vector3f y{ 0.0f, r, 0.0f };
				const Vector3f z{ 0.0f, 0.0f, r };
				const LinearColor& color{ selected ? kSelectedColor : kJointColor };
				DebugDraw::Line(position - x, position + x, color, 0.0f, /*depthTest*/ false);
				DebugDraw::Line(position - y, position + y, color, 0.0f, /*depthTest*/ false);
				DebugDraw::Line(position - z, position + z, color, 0.0f, /*depthTest*/ false);
			}
		}
	}

	bool AnimationPreviewController::ConsumeReadyDocument(AnimPreviewDocumentInfo& outInfo)
	{
		if (!_documentReady || !_skeleton)
		{
			return false;
		}
		_documentReady = false;
		outInfo.skeletonGuid = _skeletonGuid;
		outInfo.clipGuid = _clipGuid;
		outInfo.requestId = _requestId;
		outInfo.skeleton = _skeleton->Skeleton();
		outInfo.clip = _clip ? _clip->Clip() : nullptr;
		outInfo.missingTrackHashes = Span<const uint64_t>{ _missingTracks.data(), _missingTracks.size() };
		return true;
	}

	bool AnimationPreviewController::ConsumeTimeChanged(AnimPreviewTimeInfo& outInfo)
	{
		if (!_timeDirty)
		{
			return false;
		}
		_timeDirty = false;
		outInfo = AnimPreviewTimeInfo{};
		outInfo.time = _time;
		outInfo.playing = _playing;
		// 選択 joint の直近評価ポーズ(Update が毎フレーム local/model を埋める。未解決なら空)。
		if (_selectedJoint != 0 && _skeleton && !_pose.model.empty())
		{
			const SkeletonData& skeleton{ *_skeleton->Skeleton() };
			for (size_t i{ 0 }; i < skeleton.joints.size() && i < _pose.model.size(); ++i)
			{
				if (skeleton.joints[i].pathHash != _selectedJoint)
				{
					continue;
				}
				outInfo.selectedJointPathHash = _selectedJoint;
				if (i < _pose.local.size())
				{
					outInfo.local = _pose.local[i];
				}
				outInfo.model = _pose.model[i];
				break;
			}
		}
		return true;
	}

	namespace
	{
		/**
		* レイ(半直線・dir は単位)と線分 [a, b] の最近接距離。outRayT = レイ側の最近接 t(0 クランプ)。
		* 無限直線の最近接 s を解いて [0,1] クランプする近似(端点近傍の誤差は picking には十分)。
		*/
		[[nodiscard]] float RaySegmentDistance(const Vector3f& origin, const Vector3f& dir,
			const Vector3f& a, const Vector3f& b, float& outRayT)
		{
			const Vector3f v{ b - a };
			const Vector3f w{ origin - a };
			const float bUV{ Vector3f::Dot(dir, v) };
			const float cVV{ Vector3f::Dot(v, v) };
			const float dUW{ Vector3f::Dot(dir, w) };
			const float eVW{ Vector3f::Dot(v, w) };
			const float denom{ cVV - bUV * bUV }; // Dot(dir,dir)=1 前提
			float s{ denom > 1.0e-8f ? (eVW - dUW * bUV) / denom : 0.0f };
			s = std::clamp(s, 0.0f, 1.0f);
			outRayT = (std::max)(0.0f, s * bUV - dUW);
			const Vector3f closestOnRay{ origin + dir * outRayT };
			const Vector3f closestOnSegment{ a + v * s };
			return (closestOnRay - closestOnSegment).Length();
		}
	}

	void AnimationPreviewController::PickJoint(const Vector3f& rayOrigin, const Vector3f& rayDir)
	{
		if (!_skeleton || _pose.model.empty())
		{
			return; // 未表示中はクリックを無視(空クリック=解除の送信もしない)
		}
		const SkeletonData& skeleton{ *_skeleton->Skeleton() };
		float bestRayT{ (std::numeric_limits<float>::max)() }; // max はマクロ衝突があるため括弧で防ぐ
		uint64_t bestJoint{ 0 };
		for (size_t i{ 0 }; i < skeleton.joints.size() && i < _pose.model.size(); ++i)
		{
			const Vector3f& position{ _pose.model[i].translation };

			// joint 位置(点)ヒット: レイからの垂線距離 ≦ 表示球相当の半径。
			{
				const Vector3f toJoint{ position - rayOrigin };
				const float rayT{ Vector3f::Dot(toJoint, rayDir) };
				const float radius{ (std::max)(_jointRadius * 2.0f, 0.008f) };
				if (rayT > 0.0f && rayT < bestRayT
					&& (toJoint - rayDir * rayT).LengthSquared() <= radius * radius)
				{
					bestRayT = rayT;
					bestJoint = skeleton.joints[i].pathHash;
				}
			}

			// ボーン(親 → 自分の八面体)ヒット: 線分距離 ≦ 描画太さ×マージン。選択は子側 joint。
			const int32_t parent{ skeleton.joints[i].parentIndex };
			if (parent >= 0)
			{
				const Vector3f& head{ _pose.model[static_cast<size_t>(parent)].translation };
				const float boneLength{ (position - head).Length() };
				if (boneLength > 1.0e-5f)
				{
					float rayT{ 0.0f };
					const float distance{ RaySegmentDistance(rayOrigin, rayDir, head, position, rayT) };
					const float radius{ std::clamp(boneLength * 0.08f, 0.003f, 0.06f) * 1.4f };
					if (rayT > 0.0f && rayT < bestRayT && distance <= radius)
					{
						bestRayT = rayT;
						bestJoint = skeleton.joints[i].pathHash;
					}
				}
			}
		}
		_pickedJoint = bestJoint; // 0 = 空クリック(エディタ側で選択解除)
		_pickedDirty = true;
		_selectedJoint = bestJoint; // 即時ハイライト(エディタの状態エコーバックが確定させる)
	}

	bool AnimationPreviewController::ConsumePickedJoint(uint64_t& outPathHash)
	{
		if (!_pickedDirty)
		{
			return false;
		}
		_pickedDirty = false;
		outPathHash = _pickedJoint;
		return true;
	}
}
