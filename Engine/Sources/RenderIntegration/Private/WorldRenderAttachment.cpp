#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/WorldPartitionRenderSink.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/AssertionMacros.h>
#include <vector>

namespace zen
{
	// WorldSubsystem の型キー用(フィールド登録なし=識別のみ)。ZenHeaderTool 管轄外(ZNCLASS ではない)ため手書き。
	ZEN_BEGIN_REFLECT_CLASS(WorldRenderAttachment)
	ZEN_END_REFLECT(WorldRenderAttachment)

	namespace
	{
		/** 生きている描画添付(作った順。ゲームスレッドだけが触る)。 */
		std::vector<WorldRenderAttachment*>& LiveAttachments() noexcept
		{
			static std::vector<WorldRenderAttachment*> live{};
			return live;
		}
	}

	WorldRenderAttachment::WorldRenderAttachment(World& world, RenderSystem& renderSystem, ResourceManager& resources)
		: WorldSubsystem{ world }
		, _scene{ renderSystem }
		, _bridge{ resources, _scene,
			renderSystem.GetRenderTextureSystem(), renderSystem.GetRenderMeshSystem(), renderSystem.GetRenderTerrainSystem() }
		, _binding{ world, _scene, resources, _bridge }
		, _partitionSink{ std::make_unique<WorldPartitionRenderSink>(*this) }
	{
		// この World の DebugDraw::*(World&, …) はこのシーンのキューへ積まれる = このシーンのビューにだけ出る。
		world.SetDebugDrawSink(&_scene.DebugLines());
		LiveAttachments().push_back(this);
	}

	Span<WorldRenderAttachment* const> WorldRenderAttachment::Live() noexcept
	{
		const std::vector<WorldRenderAttachment*>& live{ LiveAttachments() };
		return Span<WorldRenderAttachment* const>{ live.data(), live.size() };
	}

	void WorldRenderAttachment::RequestSkinFrame(const ISkinnedPoseSource* const animation, const SkinnedLodView& lodView) noexcept
	{
		_skinFrameRequest.animation = animation;
		_skinFrameRequest.lodView = lodView;
		_hasSkinFrameRequest = true;
	}

	bool WorldRenderAttachment::TakeSkinFrameRequest(SkinFrameRequest& out) noexcept
	{
		if (!_hasSkinFrameRequest)
		{
			return false;
		}
		out = _skinFrameRequest;
		_skinFrameRequest = SkinFrameRequest{};
		_hasSkinFrameRequest = false;
		return true;
	}

	WorldRenderAttachment::~WorldRenderAttachment()
	{
		std::erase(LiveAttachments(), this);
		// シーン(キューの持ち主)より World が長生きする = 先に外す(以後の線は捨てる)。
		if (GetWorld().DebugDrawSink() == &_scene.DebugLines())
		{
			GetWorld().SetDebugDrawSink(nullptr);
		}
	}

	WorldRenderAttachment& GetWorldRenderAttachment(World& world)
	{
		WorldRenderAttachment* attachment{ world.Subsystems().Get<WorldRenderAttachment>() };
		ZEN_CHECK(attachment != nullptr); // この World は描画添付を持つ前提の文脈で呼ばれている
		return *attachment;
	}
}

// この TU の静的登録子を消させないリンクアンカー(<Module>Module.cpp が ZEN_PULL_TU で参照)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_STATIC_REGISTRATION_TU(RenderIntegrationWorldRenderAttachment)
