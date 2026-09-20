#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnEngine/Entity/World.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理光量 → FP16 内部レンジ)
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/DirectionalLightFeature.h>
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

		// キーライト(太陽)。HDR キューブ環境を出している間は大気散乱を止めるので、SkyAtmosphereParams の
		// 太陽は**描画に効かない** — 環境の IBL だけになり、EV100=16(日中)の固定露出では影側の明るさしか
		// 出ない。同じ向き・同じ物理値(晴天 ≈ 10 万 lux)の平行光源を 1 本置いて、環境=空、キーライト=太陽の
		// 屋外ライティングとして成立させる。影は落とさない(プレビューは床を持たず、CSM のコストだけ増える)。
		GpuDirectionalLight keyLight{};
		keyLight.color[0] = 1.0f;
		keyLight.color[1] = 1.0f;
		keyLight.color[2] = 0.92f;
		keyLight.intensity = kSunIlluminanceLux * kLightPreExposure;
		keyLight.direction[0] = -skyParams.sunDirection[0]; // 進行方向 = 太陽の逆
		keyLight.direction[1] = -skyParams.sunDirection[1];
		keyLight.direction[2] = -skyParams.sunDirection[2];
		// ハンドルは保持しない: プレビューシーンのライトは寿命 = シーンそのもの(World ごと破棄される)。
		(void)_render->Scene().GetDirectionalLightFeature().AcquireLight(keyLight, /*castShadows*/ false);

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
		RenderSceneWriteGate::NoteWrite(u8"PreviewScene::SetEnvironmentCube");
		_render->Scene().GetSkyLightFeature().SetCubeSource(cubeSrv);
	}

	void PreviewScene::SetEnvironmentTransform(const float yawRadians, const float intensity)
	{
		RenderSceneWriteGate::NoteWrite(u8"PreviewScene::SetEnvironmentTransform");
		_render->Scene().GetSkyLightFeature().SetCubeSourceTransform(yawRadians, intensity);
	}

	void PreviewScene::EndFrame()
	{
		_render->EndFrame();
	}
}
