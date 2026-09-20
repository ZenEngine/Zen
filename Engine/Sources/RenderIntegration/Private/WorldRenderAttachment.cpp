#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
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
	{
	}

	void WorldRenderAttachment::EndFrame()
	{
		// 描画発行の**後**に走る書き込み(prevTransform の追従・retire 済み GPU 実体の破棄)。単一スレッドの今は
		// Execute 済みなので安全だが、sim と描画を重ねるなら「描画側がそのフレームを処理し終えた後」へ移す対象
		// (GPU フェンスは未記録の CPU 借用参照を守らない)。ゲートには窓外書き込みとして現れる。
		RenderSceneWriteGate::NoteWrite(u8"WorldRenderAttachment::EndFrame");
		_scene.GetMeshFeature().EndFrame(); // TAA velocity 用: prevTransform を現 transform へ追従
		_bridge.EndFrame();                 // hot-reload で retire した旧 GPU 実体の破棄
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
