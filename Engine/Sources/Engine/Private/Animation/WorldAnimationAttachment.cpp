#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h> // IsGameplayOpen(ゲーム用シミュレーションの門)
#include <ZnEngine/Gameplay/WorldGameClock.h>    // WorldDeltaSeconds(デバッグ Pause/Step)
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimLayers.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResAnimBlendSpace.h>
#include <ZnEngine/Assets/Products/AnimBlendSpaceProduct.h>
#include <ZnEngine/Animation/AnimIk.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Animation/AnimGroundProbe.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>
#include <cstdint>
#include <utility>
#include <string>
#include <cstddef>
#include <unordered_map>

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
		: WorldBindingSubsystem{ world } // 観測者と変更の購読は基底(RAII)
		, _world{ world }
		, _resources{ resources }
	{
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
		// 観測者と変更の購読は基底の dtor が解除する。tick は TickFunction の RAII が解除する。
		g_liveAttachments.erase(std::remove(g_liveAttachments.begin(), g_liveAttachments.end(), this), g_liveAttachments.end());
	}

	//--- 結線層の契約(WorldBindingSubsystem。Ready / Added / 変更は同期点 = EvaluatePoses の先頭とコマンドの直前)---

	bool WorldAnimationAttachment::IsRelevant(const EntityComponent& component) const
	{
		return Cast<const SkinnedMeshComponent>(&component) != nullptr || Cast<const AnimationComponent>(&component) != nullptr;
	}

	WorldBindingSubsystem::BindResult WorldAnimationAttachment::Bind(const EntityHandle id, Entity& entity)
	{
		if (entity.FindComponentByType<SkinnedMeshComponent>() == nullptr)
		{
			Unbind(id); // AnimationComponent だけ = 評価の器は要らない
			return BindResult::NotNeeded;
		}
		// 結線時に写す値は無い(メッシュ・スケルトン・既定クリップは Gather が毎回正本から引く)ので、既にある器は**保つ**
		// (作り直すと再生中のハンドル・時刻・レイヤー・IK が消える)。
		_states.try_emplace(id.raw);
		return BindResult::Bound;
	}

	void WorldAnimationAttachment::Unbind(const EntityHandle id)
	{
		const auto it{ _states.find(id.raw) };
		if (it != _states.end())
		{
			ReleaseAllActions(it->second); // ハンドルは stale(entity 破棄・SkinnedMesh の除去)
			_states.erase(it);
		}
	}

	bool WorldAnimationAttachment::UnbindComponent(const EntityHandle id, Entity& /*entity*/, EntityComponent& component)
	{
		if (Cast<SkinnedMeshComponent>(&component) != nullptr)
		{
			Unbind(id);
			return true;
		}
		return false; // AnimationComponent の除去 = 既定クリップが無くなるだけ(Gather が bind ポーズへ遷移する)。器は保つ
	}

	WorldBindingSubsystem::ChangeAction WorldAnimationAttachment::OnBoundEntityChanged(EntityHandle /*id*/, Entity& /*entity*/, const EntityChangeRecord& /*change*/)
	{
		return ChangeAction::None; // 値は Gather が毎回読む(スケルトンの差し替えも Gather が検出して pathToJoint を作り直す)
	}

	WorldAnimationAttachment::PoseState* WorldAnimationAttachment::FindStateForCommand(const EntityHandle id)
	{
		auto it{ _states.find(id.raw) };
		if (it == _states.end())
		{
			// 同じフレームの spawn → Play: Ready の結線要求はまだ同期点を通っていない。ここで通す(Bind は器を置くだけで安い。
			// Ready 前・SkinnedMesh 無し・結線を取り逃した Entity はそのまま無い)。
			ProcessBindRequests();
			it = _states.find(id.raw);
		}
		return it != _states.end() ? &it->second : nullptr;
	}

	//--- AnimationController(コマンドはハンドル即返し・適用は Gather)---

	AnimPlaybackHandle WorldAnimationAttachment::Play(const EntityHandle id, const AnimPlayRequest& request)
	{
		PoseState* const found{ FindStateForCommand(id) };
		const bool hasClip{ request.clip.GetResourceId().IsValid() };
		const bool hasBlendSpace{ request.blendSpace.GetResourceId().IsValid() };
		if (found == nullptr || hasClip == hasBlendSpace) // 再生源はどちらか一方
		{
			return AnimPlaybackHandle{};
		}
		PoseState& state{ *found };
		const bool hasAction{ !(state.action.key == AnimPlaybackKey::invalid()) };
		if (hasAction && request.priority < state.action.priority)
		{
			return AnimPlaybackHandle{}; // 低 priority の Play は無視(§2 決定=最小意味論)
		}
		ReleaseAction(state.action); // 同等以上は置換(旧ハンドルは stale)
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

	WorldAnimationAttachment::ActionState* WorldAnimationAttachment::FindAction(const AnimPlaybackHandle handle,
		PoseState*& outState, uint32_t& outSlot)
	{
		const PoseState* constState{ nullptr };
		const ActionState* const action{ std::as_const(*this).FindAction(handle, constState, outSlot) };
		outState = const_cast<PoseState*>(constState);
		return const_cast<ActionState*>(action);
	}

	const WorldAnimationAttachment::ActionState* WorldAnimationAttachment::FindAction(const AnimPlaybackHandle handle,
		const PoseState*& outState, uint32_t& outSlot) const
	{
		outState = nullptr;
		outSlot = 0;
		const uint64_t* const entityRaw{ _handles.Resolve(handle) };
		if (entityRaw == nullptr)
		{
			return nullptr; // stale
		}
		const auto it{ _states.find(*entityRaw) };
		if (it == _states.end())
		{
			return nullptr;
		}
		const PoseState& state{ it->second };
		if (state.action.key == handle.key)
		{
			outState = &state;
			return &state.action;
		}
		for (uint32_t i = 0; i < kMaxAnimLayers; ++i)
		{
			if (state.layers[i].action.key == handle.key)
			{
				outState = &state;
				outSlot = i + 1;
				return &state.layers[i].action;
			}
		}
		return nullptr;
	}

	void WorldAnimationAttachment::Stop(const AnimPlaybackHandle handle, const float fadeOut)
	{
		PoseState* state{ nullptr };
		uint32_t slot{ 0 };
		ActionState* const action{ FindAction(handle, state, slot) };
		if (action == nullptr)
		{
			if (_handles.IsValid(handle))
			{
				_handles.Unregister(handle); // 台帳と状態の不整合は台帳側を掃除
			}
			return;
		}
		ReleaseAction(*action);
		if (slot == 0)
		{
			state->pendingFade = fadeOut; // 次の Gather が既定クリップ/bind へクロスフェード
			return;
		}
		// レイヤー: 次の Gather で slot の出力を snapshot して再生を捨てる(AnimationLayersIk.md §2-4)。
		LayerSlot& layer{ state->layers[slot - 1] };
		layer.pendingStop = true;
		layer.pendingStopFade = fadeOut;
	}

	void WorldAnimationAttachment::SetRate(const AnimPlaybackHandle handle, const float rate)
	{
		PoseState* state{ nullptr };
		uint32_t slot{ 0 };
		ActionState* const action{ FindAction(handle, state, slot) };
		if (action == nullptr)
		{
			return;
		}
		action->settings.rate = rate;
		if (slot == 0)
		{
			if (action->started && state->source == PoseSource::Action)
			{
				state->playback.SetRate(rate);
			}
		}
		else if (action->started)
		{
			state->layers[slot - 1].playback.SetRate(rate);
		}
	}

	void WorldAnimationAttachment::SetBlendParameter(const AnimPlaybackHandle handle, const float value)
	{
		PoseState* state{ nullptr };
		uint32_t slot{ 0 };
		ActionState* const action{ FindAction(handle, state, slot) };
		if (action == nullptr || !action->blendSpace.GetResourceId().IsValid())
		{
			return;
		}
		action->blendParameter = value;
		if (slot == 0)
		{
			if (action->started && state->source == PoseSource::Action)
			{
				state->playback.SetBlendParameter(value);
			}
		}
		else if (action->started)
		{
			state->layers[slot - 1].playback.SetBlendParameter(value);
		}
	}

	bool WorldAnimationAttachment::TryStartBlendAction(ActionState& action, PlaybackState& playback,
		const AnimPlaySettings& settings, TResourcePtr<ResAnimClip>& boundClip,
		TResourcePtr<ResAnimBlendSpace>& boundBlendSpace, std::vector<TResourcePtr<ResAnimClip>>& boundBlendClips)
	{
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
		playback.PlayBlend(Span<const AnimBlendSampleInput>{ inputs.data(), inputs.size() }, blend, settings);
		boundClip = TResourcePtr<ResAnimClip>{ nullptr };
		boundBlendSpace = action.blendSpace;
		boundBlendClips = std::move(clips); // playback の生ポインタの寿命保証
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

			// レイヤーと IK(AnimationLayersIk.md)。
			for (uint32_t i = 0; i < kMaxAnimLayers; ++i)
			{
				const LayerSlot& layer{ state.layers[i] };
				if (!layer.playing && !layer.hasSnapshot)
				{
					continue;
				}
				ZEN_LOG(LogAnimation, Info,
					u8"[anim.dump] {Entity}:   layer {Slot}: playing={Playing} mode={Mode} weight={Weight} mask={MaskCount} "
					u8"time={Time} transition={Elapsed}/{Duration}s snapshot={Snapshot}",
					name.c_str(), i + 1, layer.playing ? 1u : 0u,
					layer.mode == AnimLayerMode::Additive ? u8"Additive" : u8"Override", layer.weight, layer.maskCount,
					layer.playback.Time(), layer.fadeElapsed, layer.fadeDuration, layer.hasSnapshot ? 1u : 0u);
			}
			for (uint32_t i = 0; i < kMaxAnimTwoBoneIks; ++i)
			{
				const TwoBoneIkState& ik{ state.twoBoneIk[i] };
				if (ik.weight.active)
				{
					ZEN_LOG(LogAnimation, Info, u8"[anim.dump] {Entity}:   two-bone IK {Slot}: weight={Weight} -> {Target}",
						name.c_str(), i, ik.weight.current, ik.weight.target);
				}
			}
			if (state.lookAt.weight.active)
			{
				ZEN_LOG(LogAnimation, Info, u8"[anim.dump] {Entity}:   look-at: joints={Count} weight={Weight} -> {Target}",
					name.c_str(), state.lookAt.request.jointCount, state.lookAt.weight.current, state.lookAt.weight.target);
			}
			if (state.footIk.weight.active)
			{
				const AnimFootIkDebug& debug{ state.footIk.debug };
				ZEN_LOG(LogAnimation, Info,
					u8"[anim.dump] {Entity}:   foot IK: weight={Weight} -> {Target} applied={Applied} probe={Probe} pelvis={Pelvis} "
					u8"legs={Legs} h0={H0} h1={H1}",
					name.c_str(), state.footIk.weight.current, state.footIk.weight.target, state.footIk.debugValid ? 1u : 0u,
					_groundProbe != nullptr ? 1u : 0u, debug.pelvisOffset, state.footIk.settings.legCount, debug.height[0],
					debug.height[1]);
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
		const PoseState* state{ nullptr };
		uint32_t slot{ 0 };
		const ActionState* const action{ FindAction(handle, state, slot) };
		if (action == nullptr)
		{
			return status;
		}
		status.playing = true;
		status.rate = action->settings.rate;
		status.blendParameter = action->blendSpace.GetResourceId().IsValid() ? action->blendParameter : 0.0f;
		if (slot == 0)
		{
			const bool applied{ action->started && state->source == PoseSource::Action };
			status.time = applied ? state->playback.Time() : action->settings.startTime;
			status.fading = applied && state->playback.IsFading();
		}
		else
		{
			const LayerSlot& layer{ state->layers[slot - 1] };
			status.time = action->started ? layer.playback.Time() : action->settings.startTime;
			status.fading = action->started && layer.fadeDuration > 0.0f; // slot の遷移(snapshot / 立ち上がり)中
		}
		return status;
	}

	Span<const AnimEventRecord> WorldAnimationAttachment::PollEvents(const AnimPlaybackHandle handle) const
	{
		const PoseState* state{ nullptr };
		uint32_t slot{ 0 };
		const ActionState* const action{ FindAction(handle, state, slot) };
		if (action == nullptr)
		{
			return {};
		}
		if (slot == 0)
		{
			return state->eval.Events();
		}
		return action->started ? state->layers[slot - 1].eval.Events() : Span<const AnimEventRecord>{};
	}

	void WorldAnimationAttachment::ReleaseAction(ActionState& action)
	{
		if (!(action.key == AnimPlaybackKey::invalid()))
		{
			_handles.Unregister(AnimPlaybackHandle{ action.key });
		}
		action = ActionState{};
	}

	void WorldAnimationAttachment::ReleaseAllActions(PoseState& state)
	{
		ReleaseAction(state.action);
		for (LayerSlot& layer : state.layers)
		{
			ReleaseAction(layer.action);
		}
	}

	//--- レイヤーと IK の Controller(AnimationLayersIk.md §2-3)---

	AnimPlaybackHandle WorldAnimationAttachment::PlayLayer(const EntityHandle id, const AnimLayerRequest& request)
	{
		PoseState* const found{ FindStateForCommand(id) };
		const bool hasClip{ request.play.clip.GetResourceId().IsValid() };
		const bool hasBlendSpace{ request.play.blendSpace.GetResourceId().IsValid() };
		if (found == nullptr || request.layer < 1 || request.layer > kMaxAnimLayers || hasClip == hasBlendSpace
			|| (request.mode == AnimLayerMode::Additive && hasBlendSpace)) // Additive の参照はクリップのフレーム 0
		{
			return AnimPlaybackHandle{};
		}
		LayerSlot& layer{ found->layers[request.layer - 1] };
		const bool hasAction{ !(layer.action.key == AnimPlaybackKey::invalid()) };
		if (hasAction && request.play.priority < layer.action.priority)
		{
			return AnimPlaybackHandle{}; // slot の今の再生より低い priority は無視
		}
		ReleaseAction(layer.action); // 同等以上は置換(旧ハンドルは stale)
		const AnimPlaybackHandle handle{ _handles.Register(id.raw) };
		layer.action.key = handle.key;
		layer.action.clip = request.play.clip;
		layer.action.blendSpace = request.play.blendSpace;
		layer.action.blendParameter = request.play.blendParameter;
		// slot の中の PlaybackState は fade 0 で切り替える(遷移は slot の snapshot が受け持つ。§2-4)。
		layer.action.settings = AnimPlaySettings{ .loop = request.play.loop, .rate = request.play.rate,
			.fade = 0.0f, .startTime = request.play.startTime };
		layer.action.priority = request.play.priority;
		layer.action.started = false;
		layer.pendingMode = request.mode;
		layer.pendingWeight = std::clamp(request.weight, 0.0f, 1.0f);
		layer.pendingMask = request.mask;
		layer.pendingMaskCount = std::min(request.maskCount, kMaxAnimBoneMaskEntries);
		layer.pendingPlayFade = std::max(request.play.fade, 0.0f); // 開始時の遷移の秒数
		// 未適用の Stop は残す(新しい再生の資産が解決待ちでも、Stop した再生は次の Gather で止まる)。
		return handle;
	}

	void WorldAnimationAttachment::IkWeight::Set(const float targetWeight, const float blendTime)
	{
		const float clampedTarget{ std::clamp(targetWeight, 0.0f, 1.0f) };
		if (active && clampedTarget == target && blendTime == lastBlendTime)
		{
			return; // 同じ要求の再送(毎フレーム Set)= 進行中のフェードの速度を保つ(残りを引き延ばさない)
		}
		if (!active)
		{
			current = 0.0f;
			active = true;
		}
		target = clampedTarget;
		lastBlendTime = blendTime;
		speed = blendTime > 0.0f ? Math::Abs(target - current) / blendTime : 0.0f;
	}

	void WorldAnimationAttachment::IkWeight::Clear(const float blendOut)
	{
		if (!active || (target == 0.0f && lastBlendTime == blendOut))
		{
			return; // 外していない / 同じ Clear の再送(フェードアウトを引き延ばさない)
		}
		target = 0.0f;
		lastBlendTime = blendOut;
		speed = blendOut > 0.0f ? current / blendOut : 0.0f;
	}

	bool WorldAnimationAttachment::IkWeight::Advance(const float deltaSeconds)
	{
		if (!active)
		{
			return false;
		}
		if (speed <= 0.0f)
		{
			current = target;
		}
		else
		{
			const float step{ speed * std::max(deltaSeconds, 0.0f) };
			current = current < target ? std::min(current + step, target) : std::max(current - step, target);
		}
		if (target <= 0.0f && current <= 0.0f)
		{
			active = false;
			return true;
		}
		return false;
	}

	void WorldAnimationAttachment::SetTwoBoneIk(const EntityHandle id, const AnimTwoBoneIkRequest& request)
	{
		PoseState* const found{ FindStateForCommand(id) };
		if (found == nullptr || request.slot >= kMaxAnimTwoBoneIks || request.endJoint == 0)
		{
			return;
		}
		TwoBoneIkState& ik{ found->twoBoneIk[request.slot] };
		const bool sameChain{ ik.weight.active && ik.request.endJoint == request.endJoint
			&& ik.request.midJoint == request.midJoint && ik.request.rootJoint == request.rootJoint };
		ik.request = request;
		ik.weight.Set(request.weight, request.blendTime);
		ik.warned = sameChain && ik.warned; // 鎖が変わったら warning を出し直す
	}

	void WorldAnimationAttachment::ClearTwoBoneIk(const EntityHandle id, const uint32_t slot, const float blendOut)
	{
		const auto it{ _states.find(id.raw) };
		if (it != _states.end() && slot < kMaxAnimTwoBoneIks)
		{
			it->second.twoBoneIk[slot].weight.Clear(blendOut);
		}
	}

	void WorldAnimationAttachment::SetLookAt(const EntityHandle id, const AnimLookAtRequest& request)
	{
		PoseState* const found{ FindStateForCommand(id) };
		if (found == nullptr || request.jointCount == 0)
		{
			return;
		}
		LookAtState& lookAt{ found->lookAt };
		const bool sameChain{ lookAt.weight.active && lookAt.request.jointCount == request.jointCount
			&& lookAt.request.joints == request.joints };
		lookAt.request = request;
		lookAt.weight.Set(request.weight, request.blendTime);
		lookAt.warned = sameChain && lookAt.warned;
	}

	void WorldAnimationAttachment::ClearLookAt(const EntityHandle id, const float blendOut)
	{
		const auto it{ _states.find(id.raw) };
		if (it != _states.end())
		{
			it->second.lookAt.weight.Clear(blendOut);
		}
	}

	void WorldAnimationAttachment::SetFootIk(const EntityHandle id, const AnimFootIkSettings& settings)
	{
		PoseState* const found{ FindStateForCommand(id) };
		if (found == nullptr || settings.legCount == 0 || settings.pelvisJoint == 0)
		{
			return;
		}
		FootIkState& foot{ found->footIk };
		if (!foot.weight.active)
		{
			foot.smoothing = AnimFootIkState{}; // 有効になり直したら平滑化は目標値から
			foot.warnedJoints = false;
			foot.warnedProbe = false;
		}
		foot.settings = settings;
		foot.weight.Set(settings.weight, settings.blendTime);
	}

	void WorldAnimationAttachment::ClearFootIk(const EntityHandle id, const float blendOut)
	{
		const auto it{ _states.find(id.raw) };
		if (it != _states.end())
		{
			it->second.footIk.weight.Clear(blendOut);
		}
	}

	bool WorldAnimationAttachment::TryGetFootIkDebug(const EntityHandle id, AnimFootIkDebug& outDebug) const
	{
		const PoseState* const state{ FindState(id.raw) };
		if (state == nullptr || !state->footIk.debugValid)
		{
			return false;
		}
		outDebug = state->footIk.debug;
		return true;
	}

	//--- 実行位相: Gather → Evaluate(純関数)→ Commit(PreRender tick 内で直列)---

	void WorldAnimationAttachment::EvaluatePoses(const float deltaSeconds)
	{
		// 結線の同期点(ComponentBinding.md D4): Ready / Ready 後の Added / 変更を引き取り、積まれた順に Bind する。
		// Gather より前 = 今フレームに完成した Entity はこの評価から対象になる。
		ProcessBindRequests();

		// §2-4 の 4 段のうち後 3 段(コマンド適用は Play/Stop/SetRate 呼び出し=Update 位相)。
		// EvaluateAnimation は EvalInput 駆動の純関数なので、Worker 化(計測後=§3-7)は
		// Gather 出力を配列に貯めて fan-out するだけでよい(境界は既に切れている)。
		// レイヤーと IK(AnimationLayersIk.md §2-2): Evaluate(ベース+レイヤー)→ IK Gather(接地レイ・ワールド目標)
		// → EvaluateIk(純関数)→ Commit。Worker 化では fan-out が 2 回になる。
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
			EvaluateLayers(state, *input.skeleton, deltaSeconds);
			AnimIkEvalInput ik{};
			if (GatherIk(entityRaw, state, deltaSeconds, ik))
			{
				ReportIkResult(entityRaw, state, EvaluateIk(ik, state.eval.pose));
			}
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
				if (TryStartBlendAction(state.action, state.playback, state.action.settings,
					state.boundClip, state.boundBlendSpace, state.boundBlendClips))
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

		// joint のパス → 番号(socket/palette と IK の joint 解決が引く。skeleton が変わったら作り直す)。
		if (state.pathSkeleton != skeleton)
		{
			state.pathToJoint.clear();
			for (size_t j = 0; j < skeleton->joints.size(); ++j)
			{
				state.pathToJoint.emplace(skeleton->joints[j].pathHash, static_cast<int32_t>(j));
			}
			state.pathSkeleton = skeleton;
		}

		GatherLayers(state);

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
		state.poseValid = true;
	}

	//--- レイヤー(AnimationLayersIk.md §2-4)---

	namespace
	{
		/** slot の遷移を始める: 直近の slot の出力を snapshot にする(取れなければ即時)。 */
		template<class TSlot>
		void BeginLayerTransition(TSlot& layer, const float fade, const SkeletonData& skeleton)
		{
			layer.fadeDuration = 0.0f;
			layer.fadeElapsed = 0.0f;
			layer.rampFromEmpty = false;
			layer.hasSnapshot = false;
			if (fade <= 0.0f || !layer.lastValid || layer.lastSkeleton != &skeleton
				|| layer.lastOutput.local.size() != skeleton.joints.size())
			{
				return;
			}
			layer.snapshot.local = layer.lastOutput.local;
			layer.snapshot.model.clear();
			layer.snapshotAffected = layer.lastAffected;
			layer.snapshotSkeleton = &skeleton;
			layer.hasSnapshot = true;
			layer.fadeDuration = fade;
		}

		/** slot の再生のインスタンスを捨てる(playback と所有を外す)。 */
		template<class TSlot>
		void ClearLayerInstance(TSlot& layer)
		{
			layer.playing = false;
			layer.playback = PlaybackState{};
			layer.boundClip = TResourcePtr<ResAnimClip>{ nullptr };
			layer.boundBlendSpace = TResourcePtr<ResAnimBlendSpace>{ nullptr };
			layer.boundBlendClips.clear();
			layer.eval.events.clear();
			layer.referenceClip = nullptr;
			layer.referenceSkeleton = nullptr;
		}
	}

	void WorldAnimationAttachment::GatherLayers(PoseState& state)
	{
		const SkeletonData& skeleton{ *state.skeleton->Skeleton() };
		for (uint32_t i = 0; i < kMaxAnimLayers; ++i)
		{
			LayerSlot& layer{ state.layers[i] };

			// Stop の持ち越し: slot の出力を snapshot にして再生を捨てる(以後 fadeOut 秒で base へ戻る)。
			if (layer.pendingStop)
			{
				layer.pendingStop = false;
				BeginLayerTransition(layer, layer.pendingStopFade, skeleton);
				ClearLayerInstance(layer);
			}

			// 新しい再生の開始(クリップ / ブレンドスペースが揃うまでは今の再生を続ける = 遅延適用)。
			ActionState& action{ layer.action };
			if (action.key == AnimPlaybackKey::invalid() || action.started)
			{
				continue;
			}
			if (action.clip.GetResourceId().IsValid() && !action.clip)
			{
				TResourcePtr<ResAnimClip> freshClip{ _resources.TryGet<ResAnimClip>(ResourceId{ action.clip.GetResourceId() }) };
				if (freshClip)
				{
					action.clip = std::move(freshClip);
				}
			}
			PlaybackState next{};
			TResourcePtr<ResAnimClip> nextClip{ nullptr };
			TResourcePtr<ResAnimBlendSpace> nextBlendSpace{ nullptr };
			std::vector<TResourcePtr<ResAnimClip>> nextBlendClips{};
			if (action.blendSpace.GetResourceId().IsValid())
			{
				if (!TryStartBlendAction(action, next, action.settings, nextClip, nextBlendSpace, nextBlendClips))
				{
					continue;
				}
			}
			else if (action.clip && action.clip->Clip() != nullptr)
			{
				next.Play(action.clip->Clip(), action.settings);
				nextClip = action.clip;
			}
			else
			{
				continue;
			}

			// 遷移: slot に何か見えていれば(再生中・snapshot のフェード中)その出力から、空なら重みを 0 から上げる。
			const bool visible{ layer.playing || layer.hasSnapshot };
			if (visible)
			{
				BeginLayerTransition(layer, layer.pendingPlayFade, skeleton);
			}
			else
			{
				layer.hasSnapshot = false;
				layer.fadeElapsed = 0.0f;
				layer.fadeDuration = layer.pendingPlayFade;
				layer.rampFromEmpty = layer.pendingPlayFade > 0.0f;
			}
			ClearLayerInstance(layer);
			layer.playback = std::move(next);
			layer.boundClip = std::move(nextClip);
			layer.boundBlendSpace = std::move(nextBlendSpace);
			layer.boundBlendClips = std::move(nextBlendClips);
			layer.playing = true;
			layer.mode = layer.pendingMode;
			layer.weight = layer.pendingWeight;
			layer.mask = layer.pendingMask;
			layer.maskCount = layer.pendingMaskCount;
			layer.maskSkeleton = nullptr; // マスクの重みを作り直す
			layer.maskWarned = false;
			action.started = true;
		}

		// マスクの重み(スケルトンかマスクが変わったら作り直す)と Additive の参照ポーズ(クリップのフレーム 0)。
		for (uint32_t i = 0; i < kMaxAnimLayers; ++i)
		{
			LayerSlot& layer{ state.layers[i] };
			if (!layer.playing)
			{
				continue;
			}
			if (layer.maskSkeleton != &skeleton)
			{
				uint32_t unknown{ 0 };
				BuildBoneMaskWeights(skeleton, Span<const AnimBoneMaskEntry>{ layer.mask.data(), layer.maskCount },
					layer.maskWeights, unknown);
				layer.maskSkeleton = &skeleton;
				if (unknown > 0 && !layer.maskWarned)
				{
					ZEN_LOG(LogAnimation, Warning,
						u8"レイヤー {Slot} のマスクに、スケルトンに無い joint が {Count} 個あります(その分は無視します)",
						i + 1, unknown);
					layer.maskWarned = true;
				}
			}
			if (layer.mode == AnimLayerMode::Additive)
			{
				const AnimClipData* const clip{ layer.playback.Clip() };
				if (clip != nullptr && (layer.referenceClip != clip || layer.referenceSkeleton != &skeleton))
				{
					SampleClip(*clip, skeleton, BuildClipRemap(*clip, skeleton), AnimFrameTime{}, layer.reference);
					layer.referenceClip = clip;
					layer.referenceSkeleton = &skeleton;
				}
			}
		}
	}

	void WorldAnimationAttachment::EvaluateLayers(PoseState& state, const SkeletonData& skeleton, const float deltaSeconds)
	{
		AnimPose& pose{ state.eval.pose };
		const size_t jointCount{ skeleton.joints.size() };
		bool changed{ false };
		for (LayerSlot& layer : state.layers)
		{
			if (layer.hasSnapshot && (layer.snapshotSkeleton != &skeleton || layer.snapshot.local.size() != jointCount))
			{
				layer.hasSnapshot = false; // スケルトンが変わった = 旧 joint 番号の snapshot は使えない(即時切り替え)
			}
			if (!layer.playing && !layer.hasSnapshot)
			{
				layer.lastValid = false;
				continue;
			}

			// 遷移の経過(実時間)。
			float alpha{ 1.0f };
			if (layer.fadeDuration > 0.0f)
			{
				layer.fadeElapsed += std::max(deltaSeconds, 0.0f);
				alpha = std::min(layer.fadeElapsed / layer.fadeDuration, 1.0f);
			}

			// 影響範囲は直近の出力の欄へ直接書く(snapshot は Gather で写し終えているので、ここで上書きしてよい)。
			std::vector<uint8_t>& affected{ layer.lastAffected };
			affected.assign(jointCount, 0);
			std::vector<float>& rampedMask{ layer.rampedMask };
			if (layer.playing)
			{
				const AnimEvalInput input{ .skeleton = &skeleton, .playback = &layer.playback, .deltaSeconds = deltaSeconds };
				EvaluateAnimation(input, layer.eval);
				const bool maskReady{ layer.maskSkeleton == &skeleton && layer.maskWeights.size() == jointCount };
				const bool referenceReady{ layer.mode != AnimLayerMode::Additive
					|| (layer.referenceSkeleton == &skeleton && layer.reference.local.size() == jointCount) };
				if (maskReady && referenceReady && layer.eval.pose.local.size() == jointCount)
				{
					// 立ち上がり: snapshot が影響していない joint は新しい再生を 0 から上げる(§2-4)。
					rampedMask = layer.maskWeights;
					for (size_t j = 0; j < jointCount; ++j)
					{
						const bool coveredBySnapshot{ layer.hasSnapshot && layer.snapshotAffected[j] != 0 };
						if (!coveredBySnapshot)
						{
							rampedMask[j] *= alpha;
						}
						affected[j] = layer.weight * layer.maskWeights[j] > 0.0f ? 1 : 0;
					}
					ApplyAnimLayer(layer.eval.pose, layer.mode == AnimLayerMode::Additive ? &layer.reference : nullptr,
						Span<const float>{ rampedMask.data(), rampedMask.size() }, layer.mode, layer.weight, pose);
					changed = true;
				}
			}
			if (layer.hasSnapshot)
			{
				const float snapshotWeight{ 1.0f - alpha };
				if (snapshotWeight > 0.0f)
				{
					BlendLayerSnapshot(layer.snapshot,
						Span<const uint8_t>{ layer.snapshotAffected.data(), layer.snapshotAffected.size() }, snapshotWeight, pose);
					for (size_t j = 0; j < jointCount; ++j)
					{
						affected[j] = static_cast<uint8_t>(affected[j] | layer.snapshotAffected[j]); // 残っている寄与も影響範囲
					}
					changed = true;
				}
			}
			if (alpha >= 1.0f)
			{
				layer.hasSnapshot = false;
				layer.rampFromEmpty = false;
				layer.fadeDuration = 0.0f;
				layer.fadeElapsed = 0.0f;
			}

			// 次の遷移の snapshot 元(slot を通した後の出力と影響範囲)。
			layer.lastOutput.local = pose.local;
			layer.lastSkeleton = &skeleton;
			layer.lastValid = layer.playing || layer.hasSnapshot;
		}
		if (changed)
		{
			ComposeModelPose(skeleton, pose);
		}
	}

	//--- IK Gather(AnimationLayersIk.md §2-2・§2-5)---

	namespace
	{
		/** entity のワールド TRS と、model ⇔ world の写し(§2-5 の量ごとの式)。 */
		struct ModelWorldMapping final
		{
			WorldTransform world{};

			[[nodiscard]] static Vector3f SafeInverse(const Vector3f& scale)
			{
				const auto inv{ [](const float s) { return Math::Abs(s) > 1.0e-8f ? 1.0f / s : 1.0f; } };
				return Vector3f{ inv(scale.GetX()), inv(scale.GetY()), inv(scale.GetZ()) };
			}
			[[nodiscard]] static Vector3f Mul(const Vector3f& a, const Vector3f& b)
			{
				return Vector3f{ a.GetX() * b.GetX(), a.GetY() * b.GetY(), a.GetZ() * b.GetZ() };
			}
			/** 位置 model → world: T + R(S ⊙ p)。 */
			[[nodiscard]] Vector3f PointToWorld(const Vector3f& p) const
			{
				return world.translation + world.rotation.RotateVector(Mul(world.scale, p));
			}
			/** 位置 world → model: S⁻¹ ⊙ R⁻¹(p − T)。 */
			[[nodiscard]] Vector3f PointToModel(const Vector3f& p) const
			{
				return Mul(SafeInverse(world.scale), world.rotation.Conjugated().RotateVector(p - world.translation));
			}
			/** 変位・方向 world → model: S⁻¹ ⊙ R⁻¹ d。 */
			[[nodiscard]] Vector3f DirectionToModel(const Vector3f& d) const
			{
				return Mul(SafeInverse(world.scale), world.rotation.Conjugated().RotateVector(d));
			}
			/** 法線 world → model: S ⊙ R⁻¹ n(逆転置)。 */
			[[nodiscard]] Vector3f NormalToModel(const Vector3f& n) const
			{
				return Mul(world.scale, world.rotation.Conjugated().RotateVector(n));
			}
			/** 回転 world → model: R⁻¹ q(スケールは入れない)。 */
			[[nodiscard]] Quaternion RotationToModel(const Quaternion& q) const
			{
				return (world.rotation.Conjugated() * q).NormalizedOr(q);
			}
		};

		/** joint のパスハッシュ → 番号(無ければ -1)。 */
		[[nodiscard]] int32_t LookupJoint(const std::unordered_map<uint64_t, int32_t>& pathToJoint, const uint64_t hash)
		{
			const auto it{ pathToJoint.find(hash) };
			return it != pathToJoint.end() ? it->second : -1;
		}

		/** 指定(0 = 既定 = child の親)で joint を引く。 */
		[[nodiscard]] int32_t LookupJointOrParent(const std::unordered_map<uint64_t, int32_t>& pathToJoint,
			const SkeletonData& skeleton, const uint64_t hash, const int32_t child)
		{
			if (hash != 0)
			{
				return LookupJoint(pathToJoint, hash);
			}
			return child >= 0 ? skeleton.joints[static_cast<size_t>(child)].parentIndex : -1;
		}

		/** 目標を解決する(World は model へ写す・Joint は joint 番号へ)。Joint の joint が無ければ false。 */
		[[nodiscard]] bool ResolveTarget(const AnimIkTarget& target, const ModelWorldMapping& mapping,
			const std::unordered_map<uint64_t, int32_t>& pathToJoint, AnimIkResolvedTarget& out)
		{
			out = AnimIkResolvedTarget{};
			switch (target.space)
			{
			case AnimIkSpace::Model:
				out.position = target.position;
				out.rotation = target.rotation;
				return true;
			case AnimIkSpace::World:
				out.position = mapping.PointToModel(target.position);
				out.rotation = mapping.RotationToModel(target.rotation);
				return true;
			case AnimIkSpace::Joint:
				out.joint = LookupJoint(pathToJoint, target.jointPathHash);
				out.position = target.position;
				out.rotation = target.rotation;
				return out.joint >= 0;
			}
			return false;
		}
	}

	void WorldAnimationAttachment::ReportIkResult(const uint64_t entityRaw, PoseState& state, const AnimIkEvalResult& result)
	{
		const Entity* const entity{ _world.GetEntity(EntityHandle{ entityRaw }) };
		const std::string name{ entity != nullptr ? std::string{ entity->GetName() } : std::string{ "?" } };
		for (uint32_t slot = 0; slot < kMaxAnimTwoBoneIks; ++slot)
		{
			TwoBoneIkState& ik{ state.twoBoneIk[slot] };
			if (result.twoBoneInvalid[slot] && !ik.warned)
			{
				ZEN_LOG(LogAnimation, Warning,
					u8"2 ボーン IK(slot {Slot})の鎖が不正です(根・中・端が親子の並びでない / 骨の長さが 0。entity={Entity})。"
					u8"この IK は掛けません", slot, name.c_str());
				ik.warned = true;
			}
		}
		if (result.lookAtInvalid && !state.lookAt.warned)
		{
			ZEN_LOG(LogAnimation, Warning,
				u8"Look-at の鎖が不正です(joint が親子の並びでない / aimAxis が 0。entity={Entity})。Look-at は掛けません",
				name.c_str());
			state.lookAt.warned = true;
		}
		if (result.footInvalid)
		{
			state.footIk.debugValid = false;
			if (!state.footIk.warnedJoints)
			{
				ZEN_LOG(LogAnimation, Warning,
					u8"Foot IK の鎖が不正です(骨盤が脚の根の祖先でない / 脚の鎖が不正。entity={Entity})。Foot IK は掛けません",
					name.c_str());
				state.footIk.warnedJoints = true;
			}
		}
	}

	bool WorldAnimationAttachment::GatherIk(const uint64_t entityRaw, PoseState& state, const float deltaSeconds,
		AnimIkEvalInput& outInput)
	{
		// 重みを進める(0 に着いた要求は状態を捨てる)。
		for (TwoBoneIkState& ik : state.twoBoneIk)
		{
			(void)ik.weight.Advance(deltaSeconds);
		}
		(void)state.lookAt.weight.Advance(deltaSeconds);
		if (state.footIk.weight.Advance(deltaSeconds))
		{
			state.footIk.smoothing = AnimFootIkState{};
		}
		state.footIk.debugValid = false;

		bool anyTwoBone{ false };
		for (const TwoBoneIkState& ik : state.twoBoneIk)
		{
			anyTwoBone = anyTwoBone || ik.weight.active;
		}
		if (!anyTwoBone && !state.lookAt.weight.active && !state.footIk.weight.active)
		{
			return false;
		}

		const SkeletonData& skeleton{ *state.skeleton->Skeleton() };
		const AnimPose& pose{ state.eval.pose };
		if (pose.model.size() != skeleton.joints.size())
		{
			return false;
		}
		ModelWorldMapping mapping{};
		mapping.world = ComputeWorldTransform(_world, EntityHandle{ entityRaw });
		const Vector3f upWorld{ 0.0f, 1.0f, 0.0f };
		const Vector3f upModel{ mapping.DirectionToModel(upWorld).NormalizedOr(Vector3f{ 0.0f, 1.0f, 0.0f }) };

		outInput = AnimIkEvalInput{};
		outInput.skeleton = &skeleton;
		outInput.deltaSeconds = deltaSeconds;
		outInput.upModel = upModel;
		const Entity* const entity{ _world.GetEntity(EntityHandle{ entityRaw }) };
		const auto entityName{ [&] { return entity != nullptr ? std::string{ entity->GetName() } : std::string{ "?" }; } };

		// 2 ボーン IK。
		for (uint32_t slot = 0; slot < kMaxAnimTwoBoneIks; ++slot)
		{
			TwoBoneIkState& ik{ state.twoBoneIk[slot] };
			if (!ik.weight.active)
			{
				continue;
			}
			AnimTwoBoneIkInput& in{ outInput.twoBone[slot] };
			in.chain.end = LookupJoint(state.pathToJoint, ik.request.endJoint);
			in.chain.mid = LookupJointOrParent(state.pathToJoint, skeleton, ik.request.midJoint, in.chain.end);
			in.chain.root = LookupJointOrParent(state.pathToJoint, skeleton, ik.request.rootJoint, in.chain.mid);
			const bool targetOk{ ResolveTarget(ik.request.target, mapping, state.pathToJoint, in.target) };
			const bool poleOk{ !ik.request.usePole || ResolveTarget(ik.request.pole, mapping, state.pathToJoint, in.pole) };
			if (in.chain.end < 0 || in.chain.mid < 0 || in.chain.root < 0 || !targetOk || !poleOk)
			{
				if (!ik.warned)
				{
					ZEN_LOG(LogAnimation, Warning,
						u8"2 ボーン IK(slot {Slot})の joint がスケルトンに見つかりません(entity={Entity})。この IK は掛けません",
						slot, entityName().c_str());
					ik.warned = true;
				}
				continue;
			}
			in.enabled = true;
			in.useTargetRotation = ik.request.useTargetRotation;
			in.usePole = ik.request.usePole;
			in.bendHint = ik.request.bendHint;
			in.weight = ik.weight.current;
		}

		// Look-at。
		if (state.lookAt.weight.active)
		{
			LookAtState& lookAt{ state.lookAt };
			AnimLookAtInput& in{ outInput.lookAt };
			const uint32_t count{ std::min(lookAt.request.jointCount, kMaxAnimLookAtJoints) };
			bool ok{ count > 0 };
			in.chain.jointCount = count;
			in.chain.aimAxis = lookAt.request.aimAxis;
			for (uint32_t i = 0; i < count; ++i)
			{
				in.chain.joints[i] = LookupJoint(state.pathToJoint, lookAt.request.joints[i]);
				in.chain.shares[i] = lookAt.request.shares[i];
				ok = ok && in.chain.joints[i] >= 0;
			}
			ok = ResolveTarget(lookAt.request.target, mapping, state.pathToJoint, in.target) && ok;
			if (ok)
			{
				in.enabled = true;
				in.maxAngleRadians = lookAt.request.maxAngleRadians;
				in.weight = lookAt.weight.current;
			}
			else if (!lookAt.warned)
			{
				ZEN_LOG(LogAnimation, Warning,
					u8"Look-at の joint がスケルトンに見つかりません(entity={Entity})。Look-at は掛けません", entityName().c_str());
				lookAt.warned = true;
			}
		}

		// Foot IK: 足首(レイヤー適用後・IK 前)の真下へ接地レイ。
		if (state.footIk.weight.active)
		{
			FootIkState& foot{ state.footIk };
			const AnimFootIkSettings& settings{ foot.settings };
			AnimFootIkInput& in{ outInput.foot };
			const uint32_t legCount{ std::min(settings.legCount, kMaxAnimFootIkLegs) };
			bool jointsOk{ legCount > 0 };
			in.legCount = legCount;
			in.pelvis = LookupJoint(state.pathToJoint, settings.pelvisJoint);
			jointsOk = jointsOk && in.pelvis >= 0;
			for (uint32_t i = 0; i < legCount; ++i)
			{
				AnimTwoBoneIkChain& chain{ in.legs[i] };
				chain.end = LookupJoint(state.pathToJoint, settings.legs[i].ankleJoint);
				chain.mid = LookupJointOrParent(state.pathToJoint, skeleton, settings.legs[i].kneeJoint, chain.end);
				chain.root = LookupJointOrParent(state.pathToJoint, skeleton, settings.legs[i].hipJoint, chain.mid);
				jointsOk = jointsOk && chain.end >= 0 && chain.mid >= 0 && chain.root >= 0;
			}
			if (!jointsOk)
			{
				if (!foot.warnedJoints)
				{
					ZEN_LOG(LogAnimation, Warning,
						u8"Foot IK の joint がスケルトンに見つかりません(entity={Entity})。Foot IK は掛けません", entityName().c_str());
					foot.warnedJoints = true;
				}
			}
			else if (_groundProbe == nullptr)
			{
				if (!foot.warnedProbe)
				{
					ZEN_LOG(LogAnimation, Warning,
						u8"Foot IK の接地レイの口がありません(物理の無い World。entity={Entity})。Foot IK は掛けません",
						entityName().c_str());
					foot.warnedProbe = true;
				}
			}
			else
			{
				const AnimGroundTraceFilter filter{ .traceChannel = settings.traceChannel, .objectTypeMask = settings.objectTypeMask };
				const float traceUp{ std::max(settings.traceUp, 0.0f) };
				const float traceLength{ traceUp + std::max(settings.traceDown, 0.0f) };
				for (uint32_t i = 0; i < legCount; ++i)
				{
					AnimFootIkGroundSample& sample{ foot.ground[i] };
					sample = AnimFootIkGroundSample{};
					const Vector3f ankleWorld{ mapping.PointToWorld(pose.model[static_cast<size_t>(in.legs[i].end)].translation) };
					AnimGroundHit hit{};
					if (traceLength > 0.0f
						&& _groundProbe->CastGroundRay(ankleWorld + upWorld * traceUp, upWorld * -1.0f, traceLength, filter, hit))
					{
						sample.hit = true;
						sample.position = mapping.PointToModel(hit.position);
						sample.normal = mapping.NormalToModel(hit.normal).NormalizedOr(upModel);
					}
				}
				in.maxPelvisDrop = settings.maxPelvisDrop;
				in.maxFootRaise = settings.maxFootRaise;
				in.maxFootAngleRadians = settings.maxFootAngleRadians;
				in.smoothingSeconds = settings.smoothingSeconds;
				in.groundHeight = settings.groundHeight;
				in.upModel = upModel;
				in.flatGroundNormalModel = mapping.NormalToModel(upWorld).NormalizedOr(upModel);
				in.weight = foot.weight.current;
				outInput.footEnabled = true;
				outInput.ground = Span<const AnimFootIkGroundSample>{ foot.ground.data(), legCount };
				outInput.footState = &foot.smoothing;
				outInput.footDebug = &foot.debug;
				foot.debugValid = true;
			}
		}
		return true;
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
