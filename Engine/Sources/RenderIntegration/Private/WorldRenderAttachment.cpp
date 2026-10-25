#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderIntegration/WorldPartitionRenderSink.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/AssertionMacros.h>

namespace zen
{
	// WorldSubsystem の型キー用(フィールド登録なし=識別のみ)。ZenHeaderTool 管轄外(ZNCLASS ではない)ため手書き。
	ZEN_BEGIN_REFLECT_CLASS(WorldRenderAttachment)
	ZEN_END_REFLECT(WorldRenderAttachment)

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
	}

	WorldRenderAttachment::~WorldRenderAttachment()
	{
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
