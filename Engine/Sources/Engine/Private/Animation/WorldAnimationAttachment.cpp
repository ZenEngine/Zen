#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h> // IsGameplayOpen(ゲーム用シミュレーションの門)
#include <ZnEngine/Gameplay/WorldGameClock.h>    // WorldDeltaSeconds(デバッグ Pause/Step)
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogAnimation, Info, All);

		// anim.dump が辿る、生きている添付(ゲームスレッドだけが触る。World ごとに 1 つ)。
		std::vector<const WorldAnimationAttachment*> g_liveAttachments{};

		zen::ConsoleCommand g_cmdAnimDump{
			u8"anim.dump",
			u8"評価中の全エンティティの再生の内訳(再生源・ブレンドのパラメータと重み・位相・フェード)をログへ出す",
			[](Span<const StringView>)
			{
				if (g_liveAttachments.empty())
				{
					ZEN_LOG(LogAnimation, Info, u8"[anim.dump] アニメーションの添付がありません");
				}
				for (const WorldAnimationAttachment* attachment : g_liveAttachments)
				{
					attachment->DumpDebug();
				}
			}
		};
	}

	// WorldSubsystem の型キー(手書き登録=フィールドなし。WorldPhysicsAttachment と同じ流儀)。
	ZEN_BEGIN_REFLECT_CLASS(WorldAnimationAttachment)
	ZEN_END_REFLECT(WorldAnimationAttachment)

	WorldAnimationAttachment::WorldAnimationAttachment(
		World& world, TickScheduler* tickScheduler, ResourceManager& resources)
		: WorldSubsystem{ world }
		, _world{ world }
		, _resources{ resources }
	{
		_world.AddObserver(*this);
		g_liveAttachments.push_back(this);
		if (tickScheduler != nullptr)
		{
			// PreRender = ゲームプレイ(Update)の結果を同フレームのポーズへ反映し、描画同期
			// (UpdateSkinnedFrames)より前に評価を終える位相。tick 内で Gather→Evaluate→Commit
			// を直列実行する(位相マップの正本コメント=AnimPlayback.h)。
			// ゲーム用シミュレーションの門が閉じている間は時間を進めない(ポーズの評価は続ける = 描画は今の姿勢)。
			// 進める量はワールド時間の delta(デバッグ Pause の止まったフレームは 0。時計の無い World は実時間の dt)。
			_tick.BindLambda([this](const TickInfo& info)
				{ EvaluatePoses(IsGameplayOpen(_world) ? WorldDeltaSeconds(_world, info.deltaSeconds) : 0.0f); });
			_tick.SetGroup(TickGroup::PreRender);
			_tick.SetPriority(0);
			_tick.SetDebugName(u8"AnimationEvaluate");
			tickScheduler->Register(_tick);
		}
	}

	WorldAnimationAttachment::~WorldAnimationAttachment()
	{
		_world.RemoveObserver(*this); // tick は TickFunction の RAII が解除する
		g_liveAttachments.erase(std::remove(g_liveAttachments.begin(), g_liveAttachments.end(), this), g_liveAttachments.end());
	}

	void WorldAnimationAttachment::BindEntity(const EntityHandle id, Entity& entity)
	{
		if (entity.FindComponentByType<SkinnedMeshComponent>() == nullptr)
		{
			return;
		}
		_states.try_emplace(id.raw); // 冪等(既存はそのまま)
	}

	void WorldAnimationAttachment::OnEntityReady(const EntityHandle id, Entity& entity)
	{
		BindEntity(id, entity);
	}

	void WorldAnimationAttachment::OnEntityDestroyed(const EntityHandle id, Entity& /*entity*/)
	{
		const auto it{ _states.find(id.raw) };
		if (it != _states.end())
		{
			ReleaseAction(it->second); // entity 破棄=該当ハンドル無効化(observer 購読の RAII 流儀)
			_states.erase(it);
		}
	}

	void WorldAnimationAttachment::OnComponentRemoving(const EntityHandle id, Entity& /*entity*/, EntityComponent& component)
	{
		if (Cast<SkinnedMeshComponent>(&component) != nullptr)
		{
			const auto it{ _states.find(id.raw) };
			if (it != _states.end())
			{
				ReleaseAction(it->second);
				_states.erase(it);
			}
		}
	}

	//--- AnimationController(コマンドはハンドル即返し・適用は Gather)---

	AnimPlaybackHandle WorldAnimationAttachment::Play(const EntityHandle id, const AnimPlayRequest& request)
	{
		const auto it{ _states.find(id.raw) };
		const bool hasClip{ request.clip.GetResourceId().IsValid() };
		const bool hasBlendSpace{ request.blendSpace.GetResourceId().IsValid() };
		if (it == _states.end() || hasClip == hasBlendSpace) // 再生源はどちらか一方
		{
			return AnimPlaybackHandle{};
		}
		PoseState& state{ it->second };
		const bool hasAction{ !(state.action.key == AnimPlaybackKey::invalid()) };
		if (hasAction && request.priority < state.action.priority)
		{
			return AnimPlaybackHandle{}; // 低 priority の Play は無視(§2 決定=最小意味論)
		}
		ReleaseAction(state); // 同等以上は置換(旧ハンドルは stale)
		const AnimPlaybackHandle handle{ _handles.Register(id.raw) };
		state.action.key = handle.key;
		state.action.clip = request.clip;
		state.action.blendSpace = request.blendSpace;
		state.action.blendParameter = request.blendParameter;
		state.action.settings = AnimPlaySettings{ .loop = request.loop, .rate = request.rate,
			.fade = request.fade, .startTime = request.startTime };
		state.action.priority = request.priority;
		state.action.started = false;
		return handle;
	}

	void WorldAnimationAttachment::Stop(const AnimPlaybackHandle handle, const float fadeOut)
	{
		const uint64_t* const entityRaw{ _handles.Resolve(handle) };
		if (entityRaw == nullptr)
		{
			return; // stale
		}
		const auto it{ _states.find(*entityRaw) };
		if (it == _states.end() || !(it->second.action.key == handle.key))
		{
			_handles.Unregister(handle); // 台帳と状態の不整合は台帳側を掃除
			return;
		}
		ReleaseAction(it->second);
		it->second.pendingFade = fadeOut; // 次の Gather が既定クリップ/bind へクロスフェード
	}

	void WorldAnimationAttachment::SetRate(const AnimPlaybackHandle handle, const float rate)
	{
		const uint64_t* const entityRaw{ _handles.Resolve(handle) };
		if (entityRaw == nullptr)
		{
			return;
		}
		const auto it{ _states.find(*entityRaw) };
		if (it == _states.end() || !(it->second.action.key == handle.key))
		{
			return;
		}
		PoseState& state{ it->second };
		state.action.settings.rate = rate;
		if (state.action.started && state.source == PoseSource::Action)
		{
			state.playback.SetRate(rate);
		}
	}

	void WorldAnimationAttachment::SetBlendParameter(const AnimPlaybackHandle handle, const float value)
	{
		const uint64_t* const entityRaw{ _handles.Resolve(handle) };
		if (entityRaw == nullptr)
		{
			return;
		}
		const auto it{ _states.find(*entityRaw) };
		if (it == _states.end() || !(it->second.action.key == handle.key)
			|| !it->second.action.blendSpace.GetResourceId().IsValid())
		{
			return;
		}
		PoseState& state{ it->second };
		state.action.blendParameter = value;
		if (state.action.started && state.source == PoseSource::Action)
		{
			state.playback.SetBlendParameter(value);
		}
	}

	bool WorldAnimationAttachment::TryStartBlendAction(PoseState& state)
	{
		ActionState& action{ state.action };
		if (!action.blendSpace)
		{
			// ロード要求はしない(ブレンドスペースは C# 側の hard 参照がピン済み。クリップはその Hard の依存)。
			TResourcePtr<ResAnimBlendSpace> fresh{ _resources.TryGet<ResAnimBlendSpace>(ResourceId{ action.blendSpace.GetResourceId() }) };
			if (!fresh)
			{
				return false;
			}
			action.blendSpace = std::move(fresh);
		}
		const Span<const AnimBlendSpaceSample> samples{ action.blendSpace->Samples() };
		std::vector<TResourcePtr<ResAnimClip>> clips{};
		std::vector<AnimBlendSampleInput> inputs{};
		clips.reserve(samples.size());
		inputs.reserve(samples.size());
		for (const AnimBlendSpaceSample& sample : samples)
		{
			TResourcePtr<ResAnimClip> clip{ _resources.TryGet<ResAnimClip>(ResourceId{ sample.clip }) };
			if (!clip || clip->Clip() == nullptr)
			{
				return false; // 全サンプルが揃うまで始めない(途中のサンプルだけ bind ポーズで混ざらないように)
			}
			inputs.push_back(AnimBlendSampleInput{ .clip = clip->Clip(), .position = sample.position, .rate = sample.rate });
			clips.push_back(std::move(clip));
		}
		const ResAnimBlendSpace& asset{ *action.blendSpace };
		const AnimBlendSettings blend{
			.parameter = action.blendParameter,
			.parameterSmoothing = asset.ParameterSmoothing(),
			.scaleRateToMatchSpeed = asset.ScaleRateToMatchSpeed(),
			.rateScaleMin = asset.RateScaleMin(),
			.rateScaleMax = asset.RateScaleMax(),
		};
		state.playback.PlayBlend(Span<const AnimBlendSampleInput>{ inputs.data(), inputs.size() }, blend, action.settings);
		state.boundClip = TResourcePtr<ResAnimClip>{ nullptr };
		state.boundBlendSpace = action.blendSpace;
		state.boundBlendClips = std::move(clips); // playback の生ポインタの寿命保証
		return true;
	}

	void WorldAnimationAttachment::DumpDebug() const
	{
		for (const auto& [entityRaw, state] : _states)
		{
			const Entity* const entity{ _world.GetEntity(EntityHandle{ entityRaw }) };
			const std::string name{ entity != nullptr ? std::string{ entity->GetName() } : std::string{ "?" } };
			const char8_t* source{ state.source == PoseSource::Action ? u8"Action"
				: state.source == PoseSource::Default ? u8"Default" : u8"None" };
			const PlaybackState& playback{ state.playback };
			if (playback.IsBlend())
			{
				const AnimBlendDebugInfo& debug{ playback.BlendDebug() };
				const Span<const AnimBlendSampleInput> samples{ playback.BlendSamples() };
				const float lowerPos{ samples.empty() ? 0.0f : samples[debug.weights.lower].position };
				const float upperPos{ samples.empty() ? 0.0f : samples[debug.weights.upper].position };
				ZEN_LOG(LogAnimation, Info,
					u8"[anim.dump] {Entity}: {Source} BlendSpace samples={Count} target={Target} smoothed={Smoothed} "
					u8"lower@{Lower}={LowerWeight} upper@{Upper}={UpperWeight} phase={Phase} rateScale={RateScale} "
					u8"cycle={Cycle}s fading={Fading}",
					name.c_str(), source, static_cast<uint32_t>(samples.size()), debug.targetParameter, debug.smoothedParameter,
					lowerPos, debug.weights.lower == debug.weights.upper ? 1.0f : 1.0f - debug.weights.upperWeight,
					upperPos, debug.weights.upperWeight, playback.Time(), debug.rateScale, debug.cycleSeconds,
					playback.IsFading() ? 1u : 0u);
			}
			else
			{
				ZEN_LOG(LogAnimation, Info,
					u8"[anim.dump] {Entity}: {Source} Clip={HasClip} time={Time} rate={Rate} loop={Loop} fading={Fading}",
					name.c_str(), source, playback.Clip() != nullptr ? 1u : 0u, playback.Time(), playback.Rate(),
					playback.Loop() ? 1u : 0u, playback.IsFading() ? 1u : 0u);
			}
		}
	}

	bool WorldAnimationAttachment::IsPlaying(const AnimPlaybackHandle handle) const
	{
		return _handles.IsValid(handle);
	}

	AnimPlaybackStatus WorldAnimationAttachment::GetStatus(const AnimPlaybackHandle handle) const
	{
		AnimPlaybackStatus status{};
		const uint64_t* const entityRaw{ _handles.Resolve(handle) };
		if (entityRaw == nullptr)
		{
			return status;
		}
		const auto it{ _states.find(*entityRaw) };
		if (it == _states.end() || !(it->second.action.key == handle.key))
		{
			return status;
		}
		const PoseState& state{ it->second };
		status.playing = true;
		status.rate = state.action.settings.rate;
		const bool applied{ state.action.started && state.source == PoseSource::Action };
		status.time = applied ? state.playback.Time() : state.action.settings.startTime;
		status.fading = applied && state.playback.IsFading();
		return status;
	}

	Span<const AnimEventRecord> WorldAnimationAttachment::PollEvents(const AnimPlaybackHandle handle) const
	{
		const uint64_t* const entityRaw{ _handles.Resolve(handle) };
		if (entityRaw == nullptr)
		{
			return {};
		}
		const auto it{ _states.find(*entityRaw) };
		if (it == _states.end() || !(it->second.action.key == handle.key))
		{
			return {};
		}
		return it->second.eval.Events();
	}

	void WorldAnimationAttachment::ReleaseAction(PoseState& state)
	{
		if (!(state.action.key == AnimPlaybackKey::invalid()))
		{
			_handles.Unregister(AnimPlaybackHandle{ state.action.key });
		}
		state.action = ActionState{};
	}

	//--- 実行位相: Gather → Evaluate(純関数)→ Commit(PreRender tick 内で直列)---

	void WorldAnimationAttachment::EvaluatePoses(const float deltaSeconds)
	{
		// §2-4 の 4 段のうち後 3 段(コマンド適用は Play/Stop/SetRate 呼び出し=Update 位相)。
		// EvaluateAnimation は EvalInput 駆動の純関数なので、Worker 化(計測後=§3-7)は
		// Gather 出力を配列に貯めて fan-out するだけでよい(境界は既に切れている)。
		for (auto& [entityRaw, state] : _states)
		{
			AnimEvalInput input{};
			if (!GatherState(entityRaw, state, input))
			{
				state.poseValid = false;
				continue;
			}
			input.deltaSeconds = deltaSeconds;
			EvaluateAnimation(input, state.eval);
			CommitState(state);
		}
	}

	bool WorldAnimationAttachment::GatherState(const uint64_t entityRaw, PoseState& state, AnimEvalInput& outInput)
	{
		Entity* const entity{ _world.GetEntity(EntityHandle{ entityRaw }) };
		if (entity == nullptr)
		{
			return false;
		}
		SkinnedMeshComponent* const meshComponent{ entity->FindComponentByType<SkinnedMeshComponent>() };
		if (meshComponent == nullptr || !meshComponent->Mesh())
		{
			return false; // メッシュ未解決(binder が解決するまでバインドポーズ=identity palette)
		}

		// skeleton 解決(mesh 側 Guid から。staleness 規則=常に正本を引く)。
		const Guid skeletonGuid{ meshComponent->Mesh()->SkeletonGuid() };
		if (!skeletonGuid.IsValid())
		{
			return false;
		}
		TResourcePtr<ResSkeleton> fresh{ _resources.TryGet<ResSkeleton>(ResourceId{ skeletonGuid }) };
		if (fresh && fresh.Get() != state.skeleton.Get())
		{
			state.skeleton = std::move(fresh);
		}
		else if (!fresh && !state.skeleton)
		{
			// skeleton は skinned mesh product の Hard import=mesh ルートの fan-out がロードする。
			// ここで要求を重ねない(解決までバインドポーズ)。
			return false;
		}
		const SkeletonData* const skeleton{ state.skeleton->Skeleton() };
		if (skeleton == nullptr || skeleton->joints.empty())
		{
			return false;
		}

		// --- コマンド適用+入力源の解決(アクション優先。無ければ AnimationComponent の既定)---
		const bool hasAction{ !(state.action.key == AnimPlaybackKey::invalid()) };
		if (hasAction)
		{
			// アクション clip の解決(解決まで現行再生を維持=遅延適用)。
			if (state.action.clip.GetResourceId().IsValid() && !state.action.clip)
			{
				// ロード要求はしない(アクション clip は C# 側の要求=ScriptHost がルート発行済み)。
				TResourcePtr<ResAnimClip> freshClip{ _resources.TryGet<ResAnimClip>(ResourceId{ state.action.clip.GetResourceId() }) };
				if (freshClip)
				{
					state.action.clip = std::move(freshClip);
				}
			}
			if (!state.action.started && state.action.blendSpace.GetResourceId().IsValid())
			{
				// ブレンドスペース: 資産と全サンプルのクリップが揃ったら始める(揃うまで現行再生を維持)。
				const bool wasDefault{ state.source == PoseSource::Default };
				const float defaultTime{ state.playback.Time() };
				if (TryStartBlendAction(state))
				{
					if (wasDefault)
					{
						state.defaultClipTime = defaultTime; // 既定クリップの時刻を退避(復帰時に再開)
					}
					state.source = PoseSource::Action;
					state.action.started = true;
				}
			}
			else if (!state.action.started && state.action.clip && state.action.clip->Clip() != nullptr)
			{
				if (state.source == PoseSource::Default)
				{
					state.defaultClipTime = state.playback.Time(); // 既定クリップの時刻を退避(復帰時に再開)
				}
				state.playback.Play(state.action.clip->Clip(), state.action.settings);
				state.boundClip = state.action.clip; // 所有を差し替え(playback の生ポインタの寿命保証)
				state.boundBlendSpace = TResourcePtr<ResAnimBlendSpace>{ nullptr };
				state.boundBlendClips.clear();
				state.source = PoseSource::Action;
				state.action.started = true;
			}
			// clip 解決待ち(started=false)の間は現行再生(既定クリップ/bind)をそのまま維持する。
		}
		else
		{
			// アクション無し=既定クリップ(AnimationComponent)。
			const AnimClipData* clipData{ nullptr };
			TResourcePtr<ResAnimClip> clip{ nullptr };
			AnimationComponent* const anim{ entity->FindComponentByType<AnimationComponent>() };
			if (anim != nullptr)
			{
				clip = anim->Clip();
				if (clip.GetResourceId().IsValid() && !clip)
				{
					// ロード要求はしない(component の clip 参照は代入境界=applier/Prefab ImportMap がルート発行済み)。
					TResourcePtr<ResAnimClip> freshClip{ _resources.TryGet<ResAnimClip>(ResourceId{ clip.GetResourceId() }) };
					if (freshClip)
					{
						clip = freshClip;
						// 解決結果を component へ書き戻す(binder の staleness 規則と同じキャッシュ)。
						anim->SetClip(std::move(freshClip));
					}
				}
				if (clip && clip->Clip() != nullptr && anim->Playing())
				{
					clipData = clip->Clip();
				}
			}
			if (clipData != nullptr)
			{
				if (state.source != PoseSource::Default || state.playback.Clip() != clipData)
				{
					// 既定クリップへ(再)束縛。Stop(fadeOut) の持ち越しがあればクロスフェードで復帰。
					state.playback.Play(clipData, AnimPlaySettings{ .loop = anim->Loop(), .rate = anim->Rate(),
						.fade = state.pendingFade, .startTime = state.defaultClipTime });
					state.boundClip = clip;
					state.boundBlendSpace = TResourcePtr<ResAnimBlendSpace>{ nullptr };
					state.boundBlendClips.clear();
					state.source = PoseSource::Default;
					state.pendingFade = 0.0f;
				}
				else
				{
					// 生存中の既定再生: rate/loop は component が正本(毎フレーム反映)。
					state.playback.SetRate(anim->Rate());
					state.playback.SetLoop(anim->Loop());
				}
			}
			else if (state.source != PoseSource::None)
			{
				state.playback.Stop(state.pendingFade); // クリップ無し=bind ポーズへ(snapshot はコピー済み)
				state.boundClip = TResourcePtr<ResAnimClip>{ nullptr };
				state.boundBlendSpace = TResourcePtr<ResAnimBlendSpace>{ nullptr };
				state.boundBlendClips.clear();
				state.source = PoseSource::None;
				state.pendingFade = 0.0f;
			}
		}

		// 前フレームの joint 位置を退避(swept bounds 用)。
		if (state.poseValid || !state.eval.pose.model.empty())
		{
			state.prevJointPositions.resize(state.eval.pose.model.size());
			for (size_t j = 0; j < state.eval.pose.model.size(); ++j)
			{
				state.prevJointPositions[j] = state.eval.pose.model[j].translation;
			}
		}

		outInput.skeleton = skeleton;
		outInput.playback = &state.playback;
		return true;
	}

	void WorldAnimationAttachment::CommitState(PoseState& state)
	{
		// ハンドル状態更新: 既定クリップの再生時刻を退避(アクション割り込み後の復帰で再開する)。
		if (state.source == PoseSource::Default)
		{
			state.defaultClipTime = state.playback.Time();
		}
		const SkeletonData* const skeleton{ state.skeleton ? state.skeleton->Skeleton() : nullptr };
		if (skeleton != nullptr && state.pathSkeleton != skeleton)
		{
			state.pathToJoint.clear();
			for (size_t j = 0; j < skeleton->joints.size(); ++j)
			{
				state.pathToJoint.emplace(skeleton->joints[j].pathHash, static_cast<int32_t>(j));
			}
			state.pathSkeleton = skeleton;
		}
		state.poseValid = true;
	}

	//--- 描画への受け渡し(binder が pull)---

	const WorldAnimationAttachment::PoseState* WorldAnimationAttachment::FindState(const uint64_t entityRaw) const
	{
		const auto it{ _states.find(entityRaw) };
		return it != _states.end() && it->second.poseValid ? &it->second : nullptr;
	}

	bool WorldAnimationAttachment::BuildPalette(const uint64_t entityRaw,
		const Span<const uint64_t> skinJointPathHashes, const Span<const float> inverseBind12,
		float* const out12PerJoint) const
	{
		const PoseState* state{ FindState(entityRaw) };
		if (state == nullptr || inverseBind12.size() != skinJointPathHashes.size() * 12)
		{
			return false;
		}
		for (size_t skinJoint = 0; skinJoint < skinJointPathHashes.size(); ++skinJoint)
		{
			float* const out{ out12PerJoint + skinJoint * 12 };
			const auto jointIt{ state->pathToJoint.find(skinJointPathHashes[skinJoint]) };
			if (jointIt == state->pathToJoint.end())
			{
				// スケルトンに無い joint(リターゲット未対応の不一致)は identity(変形なし)。
				for (int i = 0; i < 12; ++i) { out[i] = 0.0f; }
				out[0] = out[5] = out[10] = 1.0f;
				continue;
			}
			float model[12]{};
			ModelTransformToMatrix3x4(state->eval.pose.model[static_cast<size_t>(jointIt->second)], model);
			MulMatrix3x4(model, inverseBind12.data() + skinJoint * 12, out);
		}
		return true;
	}

	bool WorldAnimationAttachment::BuildSweptBounds(const uint64_t entityRaw,
		const Span<const uint64_t> skinJointPathHashes, const Span<const float> jointBounds,
		Vector3f& outCenter, float& outRadius) const
	{
		const PoseState* state{ FindState(entityRaw) };
		if (state == nullptr || jointBounds.size() != skinJointPathHashes.size())
		{
			return false;
		}
		float minX{ FLT_MAX }, minY{ FLT_MAX }, minZ{ FLT_MAX };
		float maxX{ -FLT_MAX }, maxY{ -FLT_MAX }, maxZ{ -FLT_MAX };
		const auto expand{ [&](const Vector3f& p, const float r)
		{
			minX = p.GetX() - r < minX ? p.GetX() - r : minX;
			minY = p.GetY() - r < minY ? p.GetY() - r : minY;
			minZ = p.GetZ() - r < minZ ? p.GetZ() - r : minZ;
			maxX = p.GetX() + r > maxX ? p.GetX() + r : maxX;
			maxY = p.GetY() + r > maxY ? p.GetY() + r : maxY;
			maxZ = p.GetZ() + r > maxZ ? p.GetZ() + r : maxZ;
		} };
		for (size_t skinJoint = 0; skinJoint < skinJointPathHashes.size(); ++skinJoint)
		{
			const auto jointIt{ state->pathToJoint.find(skinJointPathHashes[skinJoint]) };
			if (jointIt == state->pathToJoint.end())
			{
				// スケルトンに無い joint は BuildPalette が identity(= bind 位置の頂点)にする。その頂点は
				// ポーズ由来の境界に入らない(bind 位置は cook AABB 側)ので、部分一致メッシュは cook の
				// 量子化 AABB(bind+自クリップ sweep 済み=保守的)へフォールバックさせる。ポーズ境界を返すと
				// binder がそれを dst 量子化窓にし、identity 頂点が窓外 = clamp(窓面へ張り付き)になる。
				return false;
			}
			const size_t j{ static_cast<size_t>(jointIt->second) };
			const auto& model{ state->eval.pose.model };
			const float r{ jointBounds[skinJoint] * (model[j].scale > 1.0f ? model[j].scale : 1.0f) };
			expand(model[j].translation, r);
			if (j < state->prevJointPositions.size())
			{
				expand(state->prevJointPositions[j], r); // swept = 前∪現(二相オクルージョンの保守化)
			}
		}
		if (minX > maxX)
		{
			return false;
		}
		outCenter = Vector3f{ (minX + maxX) * 0.5f, (minY + maxY) * 0.5f, (minZ + maxZ) * 0.5f };
		const float ex{ (maxX - minX) * 0.5f }, ey{ (maxY - minY) * 0.5f }, ez{ (maxZ - minZ) * 0.5f };
		outRadius = std::sqrt(ex * ex + ey * ey + ez * ez);
		return true;
	}

	bool WorldAnimationAttachment::TryGetSocketTransform(const EntityHandle id, const uint64_t jointPathHash, AnimTransform& outModel) const
	{
		const PoseState* state{ FindState(id.raw) };
		if (state == nullptr)
		{
			return false;
		}
		const auto it{ state->pathToJoint.find(jointPathHash) };
		if (it == state->pathToJoint.end())
		{
			return false;
		}
		outModel = state->eval.pose.model[static_cast<size_t>(it->second)];
		return true;
	}

	int32_t WorldAnimationAttachment::FindJointIndex(const EntityHandle id, const uint64_t jointPathHash) const
	{
		const PoseState* state{ FindState(id.raw) };
		if (state == nullptr)
		{
			return -1;
		}
		const auto it{ state->pathToJoint.find(jointPathHash) };
		return it != state->pathToJoint.end() ? it->second : -1;
	}
}
