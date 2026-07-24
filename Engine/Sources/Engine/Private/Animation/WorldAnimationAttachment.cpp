#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Reflection/Cast.h>
#include <cfloat>
#include <cmath>

namespace zen
{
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
		if (tickScheduler != nullptr)
		{
			// PreRender = ゲームプレイ(Update)の結果を同フレームのポーズへ反映し、描画同期
			// (UpdateSkinnedFrames)より前に評価を終える位相。
			_tick.BindLambda([this](const TickInfo& info) { EvaluatePoses(info.deltaSeconds); });
			_tick.SetGroup(TickGroup::PreRender);
			_tick.SetPriority(0);
			_tick.SetDebugName(u8"AnimationEvaluate");
			tickScheduler->Register(_tick);
		}
	}

	WorldAnimationAttachment::~WorldAnimationAttachment()
	{
		_world.RemoveObserver(*this); // tick は TickFunction の RAII が解除する
	}

	void WorldAnimationAttachment::BindEntity(const EntityId id, Entity& entity)
	{
		if (entity.FindComponentByType<SkinnedMeshComponent>() == nullptr)
		{
			return;
		}
		_states.try_emplace(id.raw); // 冪等(既存はそのまま)
	}

	void WorldAnimationAttachment::OnEntityReady(const EntityId id, Entity& entity)
	{
		BindEntity(id, entity);
	}

	void WorldAnimationAttachment::OnEntityDestroyed(const EntityId id, Entity& /*entity*/)
	{
		_states.erase(id.raw);
	}

	void WorldAnimationAttachment::OnComponentRemoving(const EntityId id, Entity& /*entity*/, EntityComponent& component)
	{
		if (Cast<SkinnedMeshComponent>(&component) != nullptr)
		{
			_states.erase(id.raw);
		}
	}

	AnimActionHandle WorldAnimationAttachment::PlayAction(const EntityId id, TResourcePtr<ResAnimClip> clip,
		const int32_t priority, const bool loop, const float rate)
	{
		const auto it{ _states.find(id.raw) };
		if (it == _states.end() || !clip.AssetId().IsValid())
		{
			return AnimActionHandle{};
		}
		PoseState& state{ it->second };
		ActionSlot slot{};
		slot.serial = state.nextSerial++;
		slot.priority = priority;
		slot.clip = std::move(clip);
		slot.rate = rate;
		slot.loop = loop;
		state.actions.push_back(std::move(slot));
		return AnimActionHandle{ .entityRaw = id.raw, .serial = state.actions.back().serial };
	}

	void WorldAnimationAttachment::StopAction(const AnimActionHandle handle)
	{
		const auto it{ _states.find(handle.entityRaw) };
		if (it == _states.end())
		{
			return;
		}
		std::erase_if(it->second.actions,
			[&](const ActionSlot& slot) { return slot.serial == handle.serial; });
	}

	bool WorldAnimationAttachment::IsActionPlaying(const AnimActionHandle handle) const
	{
		const auto it{ _states.find(handle.entityRaw) };
		if (it == _states.end())
		{
			return false;
		}
		for (const ActionSlot& slot : it->second.actions)
		{
			if (slot.serial == handle.serial)
			{
				return true;
			}
		}
		return false;
	}

	void WorldAnimationAttachment::EvaluatePoses(const float deltaSeconds)
	{
		for (auto& [entityRaw, state] : _states)
		{
			EvaluateState(entityRaw, state, deltaSeconds);
		}
	}

	void WorldAnimationAttachment::EvaluateState(const uint64_t entityRaw, PoseState& state, const float deltaSeconds)
	{
		state.poseValid = false;
		Entity* const entity{ _world.GetEntity(EntityId{ entityRaw }) };
		if (entity == nullptr)
		{
			return;
		}
		SkinnedMeshComponent* const meshComponent{ entity->FindComponentByType<SkinnedMeshComponent>() };
		if (meshComponent == nullptr || !meshComponent->Mesh())
		{
			return; // メッシュ未解決(binder が解決するまでバインドポーズ=identity palette)
		}

		// skeleton 解決(mesh 側 Guid から。staleness 規則=常に正本を引く)。
		const Guid skeletonGuid{ meshComponent->Mesh()->SkeletonGuid() };
		if (!skeletonGuid.IsValid())
		{
			return;
		}
		TResourcePtr<ResSkeleton> fresh{ _resources.TryGet<ResSkeleton>(AssetId{ skeletonGuid }) };
		if (fresh && fresh.Get() != state.skeleton.Get())
		{
			state.skeleton = std::move(fresh);
		}
		else if (!fresh && !state.skeleton)
		{
			const AssetId missing{ skeletonGuid };
			_resources.Prefetch(Span<const AssetId>{ &missing, 1 });
			return;
		}
		const SkeletonData* const skeleton{ state.skeleton->Skeleton() };
		if (skeleton == nullptr || skeleton->joints.empty())
		{
			return;
		}

		// アクティブなクリップ: priority 最高のアクション(全取り)。無ければ AnimationComponent の既定。
		const AnimClipData* clipData{ nullptr };
		float* timeSlot{ nullptr };
		float rate{ 1.0f };
		bool loop{ true };
		{
			ActionSlot* top{ nullptr };
			for (ActionSlot& slot : state.actions)
			{
				if (slot.clip.AssetId().IsValid() && !slot.clip)
				{
					TResourcePtr<ResAnimClip> freshClip{ _resources.TryGet<ResAnimClip>(AssetId{ slot.clip.AssetId() }) };
					if (freshClip) { slot.clip = std::move(freshClip); }
				}
				if (slot.clip && slot.clip->Clip() != nullptr
					&& (top == nullptr || slot.priority > top->priority))
				{
					top = &slot;
				}
			}
			if (top != nullptr)
			{
				clipData = top->clip->Clip();
				timeSlot = &top->time;
				rate = top->rate;
				loop = top->loop;
			}
			else if (AnimationComponent* const anim{ entity->FindComponentByType<AnimationComponent>() })
			{
				TResourcePtr<ResAnimClip> clip{ anim->Clip() };
				if (clip.AssetId().IsValid() && !clip)
				{
					TResourcePtr<ResAnimClip> freshClip{ _resources.TryGet<ResAnimClip>(AssetId{ clip.AssetId() }) };
					if (freshClip)
					{
						clip = freshClip;
						// 解決結果を component へ書き戻す(binder の staleness 規則と同じキャッシュ)。
						anim->SetClip(std::move(freshClip));
					}
					else
					{
						const AssetId missing{ clip.AssetId() };
						_resources.Prefetch(Span<const AssetId>{ &missing, 1 });
					}
				}
				if (clip && clip->Clip() != nullptr && anim->Playing())
				{
					clipData = clip->Clip();
					timeSlot = &state.defaultClipTime;
					rate = anim->Rate();
					loop = anim->Loop();
				}
			}
		}

		// 前フレームの joint 位置を退避(swept bounds 用)。
		if (state.poseValid || !state.pose.model.empty())
		{
			state.prevJointPositions.resize(state.pose.model.size());
			for (size_t j = 0; j < state.pose.model.size(); ++j)
			{
				state.prevJointPositions[j] = state.pose.model[j].translation;
			}
		}

		// サンプル(クリップ無し=bind)→ model 合成。
		if (clipData != nullptr && timeSlot != nullptr)
		{
			*timeSlot += deltaSeconds * rate;
			if (!loop && *timeSlot > clipData->duration)
			{
				*timeSlot = clipData->duration; // 終端保持(アクションの自動除去は将来: 完了通知と併せて)
			}
			if (state.remapClip != clipData || state.remapSkeleton != skeleton)
			{
				state.remap = BuildClipRemap(*clipData, *skeleton);
				state.remapClip = clipData;
				state.remapSkeleton = skeleton;
			}
			SampleClip(*clipData, *skeleton, state.remap,
				MakeFrameTime(*clipData, *timeSlot, loop), state.pose);
		}
		else
		{
			SampleBindPose(*skeleton, state.pose);
		}
		ComposeModelPose(*skeleton, state.pose);

		if (state.pathSkeleton != skeleton)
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
			ModelTransformToMatrix3x4(state->pose.model[static_cast<size_t>(jointIt->second)], model);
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
				continue;
			}
			const size_t j{ static_cast<size_t>(jointIt->second) };
			const float r{ jointBounds[skinJoint] * (state->pose.model[j].scale > 1.0f ? state->pose.model[j].scale : 1.0f) };
			expand(state->pose.model[j].translation, r);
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

	bool WorldAnimationAttachment::TryGetSocketTransform(const EntityId id, const uint64_t jointPathHash, AnimTransform& outModel) const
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
		outModel = state->pose.model[static_cast<size_t>(it->second)];
		return true;
	}

	int32_t WorldAnimationAttachment::FindJointIndex(const EntityId id, const uint64_t jointPathHash) const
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
