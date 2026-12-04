#include "SkyAtmosphereRenderer.h"
#include "../Pipeline/PipelineCommon.h"
#include <ZnShaders/SkyAtmosphere/SkyTransmittanceLut.CsSkyTransmittanceLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyMultiScatteringLut.CsSkyMultiScatteringLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyViewLut.CsSkyViewLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyAerialPerspectiveLut.CsSkyAerialPerspectiveLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyRayMarching.PsSkyRayMarching.g.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <cstring>

namespace zen
{
	SkyAtmosphereRenderer::SkyAtmosphereRenderer(rhi::Device& device, ShaderLibrary&, PsoCache&)
		: _device{ device }
	{
	}

	namespace
	{
		/** 永続 LUT(透過率 / 多重散乱)の定常状態。書いたグラフも読むだけのグラフも、終わりにここへ戻す。 */
		constexpr rhi::PipelineAccess kStaticLutSteadyAccess{ rhi::PipelineAccess::SrvCompute };

		/**
		* 透過率 LUT と多重散乱 LUT の入力 = 定数からビュー・カメラ・太陽・画面に依存する欄を 0 にしたバイト列。
		* 2 つの LUT のシェーダ(SkyTransmittanceLut / SkyMultiScatteringLut)はこれ以外を読まない
		* (多重散乱 LUT は太陽天頂角を LUT の軸として全方向ぶん積分し、照度 1 で作る)。
		* 定数に欄が増えたときは、既定で key に入る(= 作り直しが増える側に倒れる。取りこぼして古い LUT を使う側には倒れない)。
		*/
		[[nodiscard]] shadergen::SkyAtmosphereConstants StaticLutKeyOf(const shadergen::SkyAtmosphereConstants& atmosphere) noexcept
		{
			shadergen::SkyAtmosphereConstants key{ atmosphere };
			std::memset(&key.skyInvViewProjCol0, 0, sizeof(Matrix44f)); // 列 0..3 は連続(AddPasses の static_assert と同じ前提)
			key.cameraPosKm = Vector3f{ 0.0f, 0.0f, 0.0f };
			key.sunDirection = Vector3f{ 0.0f, 0.0f, 0.0f };
			key.sunIlluminance = Vector3f{ 0.0f, 0.0f, 0.0f };
			key.screenResolution = Vector2f{ 0.0f, 0.0f };
			return key;
		}
	}

	SkyAtmosphereRenderer::Output SkyAtmosphereRenderer::AddPasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
		const DirectionalLightFeature* directionalLights, SkyLightFeature* skyLight, RenderView& view,
		const RGTextureHandle sceneColor, const RGTextureHandle sceneDepth)
	{

		const SkyAtmosphereParams& params{ sky.Parameters() };

		// ---- GPU 定数(SkyAtmosphereCommon.slang の SkyAtmosphereConstants の生成ミラー)を組み立てる。
		//      各パスの execute で XxxPassConstants(b2)へネストして upload する。 ----
		shadergen::SkyAtmosphereConstants atmosphere{};

		// world(Y-up・任意単位)→ スカイ空間(惑星中心原点・Z-up・km)。
		// X+90° 回転(Y_w→Z_sky, Z_w→-Y_sky)+ 一様スケール km + Z 平行移動(world Y=0 が地表)。
		const float km{ params.kilometersPerWorldUnit };
		const Matrix44f skyFromWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ km, km, km },
			Quaternion::FromRotationX(0.5f * Math::Pi),
			Vector3f{ 0.0f, 0.0f, params.bottomRadiusKm }) };
		const Matrix44f skyInvViewProj{ skyFromWorld * view.GetViewProj().InverseFast() };
		// 列 0..3 は連続配置(.g.h の offsetof static_assert が保証)なので行列を丸ごと memcpy できる。
		static_assert(sizeof(Matrix44f) == 4 * sizeof(Vector4f));
		std::memcpy(&atmosphere.skyInvViewProjCol0, &skyInvViewProj, sizeof(Matrix44f));
		// エアリアルパースペクティブ LUT(32² のフロクセル)は unjittered で組む。LUT は 1 テクセルが 20 画素超で
		// サブピクセルジッタに意味が無く、雲(unjittered レイ・4x4 の時間再構成)がこれを読むと、各位相が
		// 確定したフレームのジッタぶん LUT の地平線勾配がずれて 2x2 市松として履歴に固定される
		// (計測: 位相平均 136〜147、r.AA 0 で消失)。
		const Matrix44f skyInvViewProjUnjittered{ skyFromWorld * view.GetUnjitteredViewProj().InverseFast() };

		// カメラ位置をスカイ空間(km・Y/Z 入替)へ変換する。
		const Vector3f cameraPosWs{ view.GetCameraPosition() };
		atmosphere.cameraPosKm = Vector3f{
			cameraPosWs.GetX() * km,
			-cameraPosWs.GetZ() * km,
			cameraPosWs.GetY() * km + params.bottomRadiusKm };

		// 太陽方向とイルミナンス。既定はシーン先頭の DirectionalLight に連動する(方向 = 進行方向の逆、
		// イルミナンス = 色 × 強度)。シーンライティングと空が1つのノブで整合する。
		// ライトが無い/連動オフならコンポーネント由来の値を使う。
		float sunWorld[3]{ params.sunDirection[0], params.sunDirection[1], params.sunDirection[2] };
		float sunIlluminance[3]{ params.sunIlluminance[0], params.sunIlluminance[1], params.sunIlluminance[2] };
		if (params.useDirectionalLightAsSun && directionalLights != nullptr)
		{
			GpuDirectionalLight light{};
			if (directionalLights->TryGetFirstLight(light))
			{
				sunWorld[0] = -light.direction[0];
				sunWorld[1] = -light.direction[1];
				sunWorld[2] = -light.direction[2];
				sunIlluminance[0] = light.color[0] * light.intensity;
				sunIlluminance[1] = light.color[1] * light.intensity;
				sunIlluminance[2] = light.color[2] * light.intensity;
			}
		}
		// スカイ空間へは回転のみ適用する(長さは binder/ライト側で正規化済み)。
		atmosphere.sunDirection = Vector3f{ sunWorld[0], -sunWorld[2], sunWorld[1] };

		const auto toVector3 = [](const float (&v)[3]) { return Vector3f{ v[0], v[1], v[2] }; };
		atmosphere.rayleighScattering = toVector3(params.rayleighScattering);
		atmosphere.mieScattering = toVector3(params.mieScattering);
		atmosphere.mieExtinction = toVector3(params.mieExtinction);
		float mieAbsorption[3];
		for (int i{ 0 }; i < 3; ++i)
		{
			const float absorption{ params.mieExtinction[i] - params.mieScattering[i] };
			mieAbsorption[i] = absorption > 0.0f ? absorption : 0.0f;
		}
		atmosphere.mieAbsorption = toVector3(mieAbsorption);
		atmosphere.absorptionExtinction = toVector3(params.absorptionExtinction);
		atmosphere.groundAlbedo = toVector3(params.groundAlbedo);
		atmosphere.sunIlluminance = toVector3(sunIlluminance);

		atmosphere.rayleighDensityExpScale = -1.0f / params.rayleighScaleHeightKm;
		atmosphere.mieDensityExpScale = -1.0f / params.mieScaleHeightKm;
		atmosphere.miePhaseG = params.miePhaseG;
		atmosphere.bottomRadiusKm = params.bottomRadiusKm;
		atmosphere.topRadiusKm = params.topRadiusKm;
		atmosphere.multipleScatteringFactor = params.multipleScatteringFactor;

		// オゾン層の 2 区間線形密度(地球: 高度 25km まで線形増加 → 以降線形減少。Bruneton の layer 定義)。
		atmosphere.absorptionDensity0LayerWidth = 25.0f;
		atmosphere.absorptionDensity0ConstantTerm = -2.0f / 3.0f;
		atmosphere.absorptionDensity0LinearTerm = 1.0f / 15.0f;
		atmosphere.absorptionDensity1ConstantTerm = 8.0f / 3.0f;
		atmosphere.absorptionDensity1LinearTerm = -1.0f / 15.0f;

		atmosphere.rayMarchMinMaxSpp = Vector2f{ params.rayMarchMinSpp, params.rayMarchMaxSpp };
		atmosphere.screenResolution = Vector2f{ static_cast<float>(view.GetWidth()), static_cast<float>(view.GetHeight()) };
		atmosphere.transmittanceLutSize = Vector2f{
			static_cast<float>(SkyAtmosphereFeature::kTransmittanceLutWidth),
			static_cast<float>(SkyAtmosphereFeature::kTransmittanceLutHeight) };
		atmosphere.skyViewLutSize = Vector2f{
			static_cast<float>(SkyAtmosphereFeature::kSkyViewLutWidth),
			static_cast<float>(SkyAtmosphereFeature::kSkyViewLutHeight) };
		atmosphere.multiScatteringLutRes = static_cast<float>(SkyAtmosphereFeature::kMultiScatteringLutRes);

		// ---- ビュー非依存の LUT(透過率 / 多重散乱)= シーンの永続テクスチャ。大気の組成が変わったときだけ積む
		//      (全ビュー・全フレームで共有)。「積んだ」の確定はグラフの実行後(AddPostExecute + WasWritten)=
		//      Compile だけで捨てられたグラフ・カリングされたパスの分は、次のビュー / フレームが積み直す。 ----
		sky.EnsureStaticLutTextures();
		const shadergen::SkyAtmosphereConstants staticLutKey{ StaticLutKeyOf(atmosphere) };
		const Span<const std::byte> staticLutKeyBytes{ reinterpret_cast<const std::byte*>(&staticLutKey), sizeof(staticLutKey) };
		const bool rebuildStaticLuts{ !sky.StaticLutsUpToDate(staticLutKeyBytes) };
		const rhi::PipelineAccess staticLutCurrent{ sky.StaticLutsInitialized() ? kStaticLutSteadyAccess : rhi::PipelineAccess::Undefined };
		const RGTextureHandle transmittanceLut{ graph.ImportTexture(u8"SkyTransmittanceLut", sky.TransmittanceLutTexture(),
			_device.GetTextureDesc(sky.TransmittanceLutTexture()), staticLutCurrent, kStaticLutSteadyAccess) };
		const RGTextureHandle multiScatteringLut{ graph.ImportTexture(u8"SkyMultiScatteringLut", sky.MultiScatteringLutTexture(),
			_device.GetTextureDesc(sky.MultiScatteringLutTexture()), staticLutCurrent, kStaticLutSteadyAccess) };

		// ---- ビュー依存の LUT(トランジェント・ビューごと・毎フレーム)。RGBA16F、CS 書き込み → 後段で SRV。 ----
		const auto makeLut = [&](const char8_t* name, uint32_t width, uint32_t height) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		const RGTextureHandle skyViewLut{ makeLut(u8"SkyViewLut",
			SkyAtmosphereFeature::kSkyViewLutWidth, SkyAtmosphereFeature::kSkyViewLutHeight) };

		rhi::TextureDesc apDesc{};
		apDesc.width = SkyAtmosphereFeature::kAerialPerspectiveResolution;
		apDesc.height = SkyAtmosphereFeature::kAerialPerspectiveResolution;
		apDesc.depthOrArraySize = static_cast<uint16_t>(SkyAtmosphereFeature::kAerialPerspectiveResolution);
		apDesc.dimension = rhi::TextureDimension::Texture3D;
		apDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		apDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle aerialPerspectiveLut{ graph.CreateTexture(u8"SkyAerialPerspectiveLut", apDesc) };

		struct SkyLutPassData
		{
			RGTextureUAV output{};
			RGTextureSRV transmittance{};
			RGTextureSRV multiScattering{};
		};

		if (rebuildStaticLuts)
		{
			// ---- 透過率 LUT(8x8 スレッドグループ)。 ----
			(void)graph.AddComputePass<SkyLutPassData>(
				u8"SkyTransmittanceLut",
				[&](ComputePassBuilder& builder, SkyLutPassData& passData)
				{
					passData.output = builder.Write(graph.CreateUAV(transmittanceLut));
				},
				[device = &_device, pipeline = sky.TransmittanceLutPipeline(), atmosphere](
					const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
				{
					// パス定数(b2)。SkyTransmittanceLut.slang の SkyTransmittanceLutPassConstants の生成ミラー。
					shadergen::gSkyTransmittanceConstantsCB constants{};
					constants.atmosphere = atmosphere;
					constants.outputUavIndex = registry.GetUavIndex(passData.output);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(
						(SkyAtmosphereFeature::kTransmittanceLutWidth + 7) / 8,
						(SkyAtmosphereFeature::kTransmittanceLutHeight + 7) / 8, 1);
				});

			// ---- 多重散乱 LUT(1 テクセル = 1 グループ、Z 64 方向を groupshared で合算)。 ----
			(void)graph.AddComputePass<SkyLutPassData>(
				u8"SkyMultiScatteringLut",
				[&](ComputePassBuilder& builder, SkyLutPassData& passData)
				{
					passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
					passData.output = builder.Write(graph.CreateUAV(multiScatteringLut));
				},
				[device = &_device, pipeline = sky.MultiScatteringLutPipeline(), atmosphere](
					const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
				{
					// パス定数(b2)。SkyMultiScatteringLut.slang の SkyMultiScatteringLutPassConstants の生成ミラー。
					shadergen::gSkyMultiScatteringConstantsCB constants{};
					constants.atmosphere = atmosphere;
					constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
					constants.outputUavIndex = registry.GetUavIndex(passData.output);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(
						SkyAtmosphereFeature::kMultiScatteringLutRes,
						SkyAtmosphereFeature::kMultiScatteringLutRes, 1);
				});

			// 実行されて両方が書かれたときだけ確定する(書いた内容 = この key。以後のビュー / フレームは読むだけ)。
			const uint64_t generation{ sky.BeginStaticLutBuild(staticLutKeyBytes) };
			graph.AddPostExecute([skyFeature = &sky, generation, transmittanceLut, multiScatteringLut](const RenderGraph& executed)
				{
					if (executed.WasWritten(transmittanceLut) && executed.WasWritten(multiScatteringLut))
					{
						skyFeature->CommitStaticLuts(generation);
					}
				});
		}

		// ---- SkyView LUT(8x8 スレッドグループ)。 ----
		(void)graph.AddComputePass<SkyLutPassData>(
			u8"SkyViewLut",
			[&](ComputePassBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.multiScattering = builder.Read(graph.CreateSRV(multiScatteringLut));
				passData.output = builder.Write(graph.CreateUAV(skyViewLut));
			},
			[device = &_device, pipeline = sky.SkyViewLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyViewLut.slang の SkyViewLutPassConstants の生成ミラー。
				shadergen::gSkyViewConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.multiScatteringLutIndex = registry.GetSrvIndex(passData.multiScattering);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(SkyAtmosphereFeature::kSkyViewLutWidth + 7) / 8,
					(SkyAtmosphereFeature::kSkyViewLutHeight + 7) / 8, 1);
			});

		// ---- Procedural SkyLight: SkyView LUT からキューブへ展開して IBL(SH9/プリフィルタ)を焼く。
		//      太陽方向・大気・カメラ高度が変わったフレームだけ焼き直す(止まった空ではキャプチャを丸ごと飛ばす)。 ----
		if (skyLight != nullptr)
		{
			skyLight->CaptureFromSkyView(graph, skyViewLut,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&atmosphere), sizeof(atmosphere) });
		}

		// ---- エアリアルパースペクティブ 3D LUT(4x4x4 スレッドグループ、32^3)。 ----
		(void)graph.AddComputePass<SkyLutPassData>(
			u8"SkyAerialPerspectiveLut",
			[&](ComputePassBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.multiScattering = builder.Read(graph.CreateSRV(multiScatteringLut));
				passData.output = builder.Write(graph.CreateUAV(aerialPerspectiveLut));
			},
			[device = &_device, pipeline = sky.AerialPerspectiveLutPipeline(), atmosphere, skyInvViewProjUnjittered](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyAerialPerspectiveLut.slang の SkyAerialPerspectiveLutPassConstants の生成ミラー。
				shadergen::gSkyAerialPerspectiveConstantsCB constants{};
				constants.atmosphere = atmosphere;
				std::memcpy(&constants.atmosphere.skyInvViewProjCol0, &skyInvViewProjUnjittered, sizeof(Matrix44f)); // LUT は unjittered
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.multiScatteringLutIndex = registry.GetSrvIndex(passData.multiScattering);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				constexpr uint32_t groups{ SkyAtmosphereFeature::kAerialPerspectiveResolution / 4 };
				commandContext.Dispatch(groups, groups, groups);
			});

		// ---- スカイ合成: 深度 + LUT 群を読み、lit color へ premultiplied alpha でブレンドする。 ----
		uint32_t skyFlags{ 0 };
		if (params.fastSky) { skyFlags |= kSkyFlagFastSky; }
		if (params.fastAerialPerspective) { skyFlags |= kSkyFlagFastAerialPerspective; }
		if (params.renderSunDisk) { skyFlags |= kSkyFlagRenderSunDisk; }

		struct SkyRayMarchPassData
		{
			RGTextureSRV transmittance{};
			RGTextureSRV multiScattering{};
			RGTextureSRV skyView{};
			RGTextureSRV aerialPerspective{};
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const SkyRayMarchPassData& skyPass{ graph.AddRasterPass<SkyRayMarchPassData>(
			u8"SkyRayMarching",
			[&](RasterPassBuilder& builder, SkyRayMarchPassData& passData)
			{
				passData.transmittance = builder.Read(graph.CreateSRV(transmittanceLut));
				passData.multiScattering = builder.Read(graph.CreateSRV(multiScatteringLut));
				passData.skyView = builder.Read(graph.CreateSRV(skyViewLut));
				passData.aerialPerspective = builder.Read(graph.CreateSRV(aerialPerspectiveLut));
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = sky.RayMarchingPipeline(), atmosphere, skyFlags](
				const RenderGraphRegistry& registry, const SkyRayMarchPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyRayMarching.slang の SkyRayMarchingPassConstants の生成ミラー。
				shadergen::gSkyRayMarchingConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittance);
				constants.multiScatteringLutIndex = registry.GetSrvIndex(passData.multiScattering);
				constants.skyViewLutIndex = registry.GetSrvIndex(passData.skyView);
				constants.aerialPerspectiveLutIndex = registry.GetSrvIndex(passData.aerialPerspective);
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				constants.flags = skyFlags;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return Output{ skyPass.output, transmittanceLut, aerialPerspectiveLut };
	}
}
