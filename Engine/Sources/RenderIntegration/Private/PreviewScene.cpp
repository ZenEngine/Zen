#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <ZnEngine/Entity/World.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理光量 → FP16 内部レンジ)
#include <ZnRenderer/RenderCommandList.h>
#include <ZnRenderer/RenderSceneWriteGate.h> // RenderSceneBarrierScope
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>

#include <ZnCore/AssertionMacros.h>

namespace zen
{
	PreviewScene::PreviewScene(RenderSystem& renderSystem, ResourceManager& resources)
		: _world{ std::make_unique<World>() }
	{
		// scene を作る = 描画側の所有物の寿命操作(GPU 資源を作る)。フレームのどこからでも呼ばれる(エディタの要求の処理)ので、
		// 描画の連鎖が手持ちのフレームを処理し終えてから行う(sim と描画を重ねるモードで、描画中に資源を作らない)。
		const RenderSceneBarrierScope barrier{};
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
		// 描画シーンへは直接書かない: 結線と同じ列(RenderCommandList)に積む。適用は次の同期点(フレーム駆動側)= 最初の描画より前。
		const RenderBindContext& context{ _render->Binding().BindContext() };
		context.commands.Push<u8"SkyAtmosphere.SetParameters">(&SkyAtmosphereFeature::SetParameters, skyParams);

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
		// 番号は結線と同じ台帳から採る(プレビューの World に平行光源の部品が置かれても重ならない)。外さない:
		// プレビューシーンのライトは寿命 = シーンそのもの(World ごと破棄される)。
		context.commands.Push<u8"DirectionalLight.Set">(&DirectionalLightFeature::Set,
			context.objectIds.directionalLights.Allocate(), keyLight, /*castShadows*/ false, DirectionalLightShadowSettings{});

		// プレビューはアセットを見るための背景=雲は不要(描画コストも削る)。空の散乱だけ残す。
		context.commands.Push<u8"Scene.SetVolumetricCloudsEnabled">(&RenderScene::SetVolumetricCloudsEnabled, false);
		// gi.bakevolume はレベルへ向けた操作。プレビュー/サムネイルのシーンは対象外にする
		// (要求はシーンごとに取り込まれるので、外さないとアセットビューアのシーンまで焼いてしまう)。
		context.commands.Push<u8"Scene.SetGiProbeBakeEnabled">(&RenderScene::SetGiProbeBakeEnabled, false);
	}

	PreviewScene::~PreviewScene()
	{
		// per-world サブシステムを逆順 Deinitialize(World dtor の残存 check を満たす)。RenderSystem より先前提。
		// scene の破棄も寿命操作(作る時と同じバリア)。
		const RenderSceneBarrierScope barrier{};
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
		_render->Binding().BindContext().commands.Push<u8"SkyLight.SetCubeSource">(&SkyLightFeature::SetCubeSource, cubeSrv);
	}

	void PreviewScene::SetEnvironmentTransform(const float yawRadians, const float intensity)
	{
		_render->Binding().BindContext().commands.Push<u8"SkyLight.SetCubeSourceTransform">(
			&SkyLightFeature::SetCubeSourceTransform, yawRadians, intensity);
	}
}
