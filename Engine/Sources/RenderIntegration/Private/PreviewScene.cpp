#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnEngine/Entity/World.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理光量 → FP16 内部レンジ)
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>

#include <ZnCore/AssertionMacros.h>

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

		// 標準ステージのライティング(既定パラメータの昼光。プレビューは「アセットが見える」ことが正義)。
		// 太陽は物理値(晴天 ≈ 10万 lux)×プリ露出で内部レンジへ(GpuLight/自動露出の EV100 換算と
		// 同じ空間 = LightUnits.h が単一の真実。生の内部値を直書きしない)。
		constexpr float kSunIlluminanceLux{ 100000.0f };
		SkyAtmosphereParams skyParams{};
		skyParams.sunDirection[0] = 0.473f;
		skyParams.sunDirection[1] = 0.743f;
		skyParams.sunDirection[2] = 0.473f;
		skyParams.sunIlluminance[0] = kSunIlluminanceLux * kLightPreExposure;
		skyParams.sunIlluminance[1] = kSunIlluminanceLux * kLightPreExposure;
		skyParams.sunIlluminance[2] = kSunIlluminanceLux * 0.92f * kLightPreExposure;
		_render->Scene().GetSkyAtmosphereFeature().SetParameters(skyParams);

		// プレビューはアセットを見るための背景=雲は不要(描画コストも削る)。空の散乱だけ残す。
		_render->Scene().SetVolumetricCloudsEnabled(false);
		// gi.bakevolume はレベルへ向けた操作。プレビュー/サムネイルのシーンは対象外にする
		// (要求はシーンごとに取り込まれるので、外さないとアセットビューアのシーンまで焼いてしまう)。
		_render->Scene().SetGiProbeBakeEnabled(false);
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

	void PreviewScene::SetEnvironmentTransform(const float yawRadians, const float intensity)
	{
		_render->Scene().GetSkyLightFeature().SetCubeSourceTransform(yawRadians, intensity);
	}

	void PreviewScene::EndFrame()
	{
		_render->EndFrame();
	}
}
