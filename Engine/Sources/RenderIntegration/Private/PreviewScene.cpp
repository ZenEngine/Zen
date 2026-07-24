#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnEngine/Entity/World.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>

#include <ZnCore/AssertionMacros.h>
#include <memory>
#include <cstdint>

namespace zen
{
	PreviewScene::PreviewScene(RenderSystem& renderSystem, ResourceManager& resources)
		: _world{ std::make_unique<World>() }
	{
		_world->Subsystems().Register<WorldRenderAttachment>(renderSystem, resources);
		const bool subsystemsInitialized{ _world->Subsystems().Initialize() };
		ZEN_ASSERT_MSG(subsystemsInitialized, u8"プレビュー World サブシステムの初期化に失敗");
		(void)subsystemsInitialized;
		_render = &_world->Subsystems().GetRequired<WorldRenderAttachment>();

		// 標準ステージのライティング(--devsky と同じ昼光。プレビューは「アセットが見える」ことが正義)。
		SkyAtmosphereParams skyParams{};
		skyParams.sunDirection[0] = 0.473f;
		skyParams.sunDirection[1] = 0.743f;
		skyParams.sunDirection[2] = 0.473f;
		skyParams.sunIlluminance[0] = 10.0f;
		skyParams.sunIlluminance[1] = 10.0f;
		skyParams.sunIlluminance[2] = 9.2f;
		_render->Scene().GetSkyAtmosphereFeature().SetParameters(skyParams);

		// プレビューはアセットを見るための背景=雲は不要(描画コストも削る)。空の散乱だけ残す。
		_render->Scene().SetVolumetricCloudsEnabled(false);
	}

	PreviewScene::~PreviewScene()
	{
		// per-world サブシステムを逆順 Deinitialize(World dtor の残存 check を満たす)。RenderSystem より先前提。
		_world->Subsystems().Deinitialize();
		_render = nullptr;
		_world.reset();
	}

	RenderScene& PreviewScene::Scene() noexcept
	{
		return _render->Scene();
	}

	void PreviewScene::SetEnvironmentCube(const uint32_t cubeSrv)
	{
		_render->Scene().GetSkyLightFeature().SetCubeSource(cubeSrv);
	}

	void PreviewScene::EndFrame()
	{
		_render->EndFrame();
	}
}
