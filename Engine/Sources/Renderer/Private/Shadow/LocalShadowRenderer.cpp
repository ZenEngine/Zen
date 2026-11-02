#include "LocalShadowRenderer.h"
#include <ZnRenderer/PsoCache.h>
#include "MeshletShadowPass.h"
#include "ShadowCascadeFit.h"
#include "ShadowDrawSupport.h"
#include "../VisBuffer/MeshletCullPass.h"
#include "../VisBuffer/MeshletScene.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/MathUtility.h>
#include <cmath>

// ポイントライト距離マップのパス定数ミラー。
#include <Passes/ShadowDistance.PsShadowDistance.g.h>

namespace zen
{
	namespace localshadowgen = generated::targets::windows_dx12;

	LocalShadowRenderer::LocalShadowRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// depth-only PSO(スポット)。面の扱い 3 種(ShadowDrawSupport.h)・パンケーキング・slope-scaled バイアス(標準 Z=正)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.ShadowDepth", "VsShadowDepth");
		desc.pixelShader = shaders.GetBytecode("Passes.ShadowDepth", "PsShadowDepth");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.depthClipEnable = false;
		desc.raster.depthBias = _settings.depthBias;
		desc.raster.slopeScaledDepthBias = _settings.slopeScaledDepthBias;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
		desc.numColorTargets = 0;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"SpotShadowDepthPipeline";
		_depthPipelines = CreateShadowPipelineSet(psoCache, desc);

		// ポイントライト距離マップ PSO(R16F 正規化距離 + D32。標準 Z・透視 90°)。
		rhi::GraphicsPipelineDesc distanceDesc{};
		distanceDesc.vertexShader = shaders.GetBytecode("Passes.ShadowDistance", "VsShadowDistance");
		distanceDesc.pixelShader = shaders.GetBytecode("Passes.ShadowDistance", "PsShadowDistance");
		distanceDesc.topology = rhi::PrimitiveTopology::TriangleList;
		distanceDesc.depthStencil.depthTestEnable = true;
		distanceDesc.depthStencil.depthWriteEnable = true;
		distanceDesc.depthStencil.depthCompareOp = rhi::CompareOp::Less;
		distanceDesc.numColorTargets = 1;
		distanceDesc.colorFormats[0] = rhi::TextureFormat::R16_Float;
		distanceDesc.depthFormat = rhi::TextureFormat::D32_Float;
		distanceDesc.debugName = u8"ShadowDistancePipeline";
		_distancePipelines = CreateShadowPipelineSet(psoCache, distanceDesc);
	}

	LocalShadowRenderer::~LocalShadowRenderer()
	{
	}

	LocalShadowOutput LocalShadowRenderer::AddPasses(RenderGraph& graph,
		const SpotLightFeature* spotLights, const PointLightFeature* pointLights, Span<const DrawPacket> packets,
		const MeshletShadowContext* meshlet, Span<const DrawPacket> maskedDistancePackets)
	{
		LocalShadowOutput output{};

		// メッシュレット GPU 駆動のライト空間カリング(透視・標準 Z)。コーン無効(CullMode::None と整合)・
		// オクルージョン無し。LOD はライトの投影方向を含めた画面誤差(lodScale = 0.5·解像度·m11)。
		const auto addMeshletCull = [&](const Matrix44f& viewProj, const Vector3f& lightPos, const Vector3f& viewForward,
			const float lodScale, const bool pancake) -> MeshletCullOutputs
		{
			MeshletCullOutputs cull{};
			if (meshlet != nullptr)
			{
				MeshletCullViewParams cullView{};
				// スポットはパンケーキング(depthClipEnable=false)= near 平面を無効化してカリングを
				// ラスタ契約と一致させる。ポイント距離マップは legacy も depth clip 有効 = 通常フラスタム。
				if (pancake)
				{
					BuildMeshletShadowFrustumPlanes(viewProj, cullView.frustumPlanes);
				}
				else
				{
					BuildMeshletFrustumPlanesStandardZ(viewProj, cullView.frustumPlanes);
				}
				cullView.cameraPos = lightPos;
				cullView.viewForward = viewForward;
				cullView.coneCullEnabled = false;
				cullView.hierarchyCull = meshlet->hierarchyCull;
				// Masked のスロットもここで拾う(インスタンスごとは除外しない)。スポットの深度はバケット毎の Masked 影 MS、
				// ポイントの距離マップは従来経路の MeshShadowDistanceMasked packet が Masked のサブメッシュを描く
				// (共有 MS は Masked のスロットを飛ばす。Docs/Design/MeshletShadowMasked.md §3.5)。
				cullView.lodScale = lodScale;
				cullView.lodPixelThreshold = meshlet->lodPixelThreshold;
				cullView.clusterLodEnabled = meshlet->clusterLodEnabled;
				cull = meshlet->cullPass->AddPasses(graph, *meshlet->scene, cullView);
			}
			return cull;
		};

		// ---- スポット(GPU バッファ順の先頭 kMaxShadowedSpots 灯。シェーダのライト index と同順)。 ----
		if (spotLights != nullptr)
		{
			// casters-first の先頭 min(kMaxShadowedSpots, casterCount) 灯だけ影マップを作る
			// (シェーダは「シャドウスロット == ライト index」で参照する)。
			const uint32_t spotCasters{ spotLights->ShadowCasterCount() };
			for (uint32_t i{ 0 }; i < LocalShadowOutput::kMaxShadowedSpots && i < spotCasters; ++i)
			{
				GpuSpotLight light{};
				if (!spotLights->TryGetLight(i, light))
				{
					break;
				}
				const Vector3f position{ light.position[0], light.position[1], light.position[2] };
				const Vector3f direction{ light.direction[0], light.direction[1], light.direction[2] };
				const float directionLength{ direction.Length() };
				if (directionLength <= 1.0e-6f)
				{
					break; // 不正な向き(index 対応を保つため以降も打ち切る)
				}
				const Vector3f forward{ direction * (1.0f / directionLength) };
				const Vector3f seed{ (std::abs(forward.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
				const Vector3f right{ Vector3f::Cross(forward, seed).NormalizedUnsafe() }; // right × up = back(右手系)
				const Vector3f up{ Vector3f::Cross(right, forward) };
				const Vector3f back{ -forward.GetX(), -forward.GetY(), -forward.GetZ() };

				// 円錐の外角ぴったりの透視(fov = 2·acos(cosOuter))。far = 減衰半径。
				// 外角は 89° を上限にする(90° で cot=0 → 全キャスターが中心 1 テクセルへ潰れて円錐全体が影、
				// 90° 超は cot<0 の鏡映投影)。binder 側も同じ上限でクランプするが、ここは最後の防壁。
				const float cosOuter{ std::fmin(std::fmax(light.cosOuter, 0.01745f), 1.0f) };
				const float fov{ 2.0f * std::acos(cosOuter) };
				const float farZ{ std::fmax(light.radius, 0.5f) };
				const Matrix44f viewProj{
					MakePerspectiveStandardZ(fov, _settings.spotNearZ, farZ) * MakeLightView(right, up, back, position) };
				output.spotMatrices[i] = viewProj;

				// LOD 換算(px): 0.5·解像度·m11(m11 = 1/tan(fov/2)。正方形)。
				const float spotLodScale{
					0.5f * static_cast<float>(_settings.spotResolution) / std::tan(fov * 0.5f) };
				const MeshletCullOutputs meshletCull{ addMeshletCull(viewProj, position, forward, spotLodScale, /*pancake=*/true) };
				// Masked のビン分け(スポットは深度の経路 = Masked のバケットを描く。ポイントの距離マップは描かない)。
				const MeshletShadowBins maskedBins{ (meshlet != nullptr && meshletCull.capacity > 0)
					? meshlet->shadowPass->AddBinPasses(graph, *meshlet->scene, meshletCull, meshletCull.meshDispatchArgs)
					: MeshletShadowBins{} };

				const rhi::GpuVirtualAddress viewConstants{ AllocateShadowViewConstants(_device, viewProj) };

				rhi::TextureDesc depthDesc{};
				depthDesc.width = _settings.spotResolution;
				depthDesc.height = _settings.spotResolution;
				depthDesc.format = rhi::TextureFormat::D32_Float;
				depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
				depthDesc.clearDepth = 1.0f;
				const RGTextureHandle shadowMap{ graph.CreateTexture(u8"SpotShadow", depthDesc) };

				struct SpotPassData
				{
					RGTextureHandle depth{};
					Span<const DrawPacket> packets{};
					MeshletShadowDraw meshletDraw{};
				};
				const SpotPassData& pass{ graph.AddRasterPass<SpotPassData>(
					u8"SpotShadow",
					[&](RasterPassBuilder& builder, SpotPassData& passData)
					{
						passData.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
						passData.packets = packets;
						if (meshlet != nullptr && meshletCull.capacity > 0)
						{
							passData.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene, meshletCull,
								RGBufferHandle{}, 0u, meshlet->material, maskedBins);
						}
					},
					[pipelines = _depthPipelines, viewConstants,
						meshletShadow = meshlet != nullptr ? meshlet->shadowPass : nullptr, viewProj](
						const RenderGraphRegistry& registry, const SpotPassData& passData, rhi::CommandContext& commandContext)
					{
						commandContext.SetPipeline(pipelines.Get(ShadowCullVariant::SingleSided));
						SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstants);
						// Masked packet は自前 PSO(マスク discard 入り depth)を尊重し、洗い済み packet は面の扱いの種類の
						// 共通 PSO で描く(CSM と同じ規約)。
						ExecuteShadowPackets(commandContext, pipelines, passData.packets, ShadowPacketMode::HonorMasked);
						if (meshletShadow != nullptr)
						{
							meshletShadow->ExecuteDepth(registry, passData.meshletDraw, commandContext, viewProj);
						}
					}) };
				output.spotMaps[i] = pass.depth;
				output.spotCount = i + 1;
			}
		}

		// ---- ポイント(先頭 1 灯・6 面の正規化距離マップ)。面基底は probe capture と同一規約。 ----
		// casters-first なので index 0 は caster が居るときだけ caster(ShadowCasterCount>0 で判定)。
		GpuPointLight pointLight{};
		if (pointLights != nullptr && pointLights->ShadowCasterCount() > 0 && pointLights->TryGetLight(0, pointLight))
		{
			struct FaceBasis final
			{
				Vector3f right;
				Vector3f up;
				Vector3f forward;
			};
			// ライティング側(SceneLighting.slang の kPointFace*)と**完全一致**させること。各面は right × up = back(右手系)。
			static const FaceBasis kFaces[LocalShadowOutput::kPointFaces]{
				{ { 0.0f, 0.0f, 1.0f },  { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } },   // +X
				{ { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f } },  // -X
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },  // +Y
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },  { 0.0f, -1.0f, 0.0f } }, // -Y
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, 1.0f } },  // +Z
				{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, -1.0f } }, // -Z
			};

			const Vector3f position{ pointLight.position[0], pointLight.position[1], pointLight.position[2] };
			const float range{ std::fmax(pointLight.radius, 0.25f) };
			const Matrix44f proj{ MakePerspectiveStandardZ(Math::HalfPi, _settings.pointNearZ, range) };

			// LOD 換算(px): fov=90° → m11=1 → 0.5·解像度。
			const float pointLodScale{ 0.5f * static_cast<float>(_settings.pointResolution) };

			for (uint32_t face{ 0 }; face < LocalShadowOutput::kPointFaces; ++face)
			{
				const FaceBasis& basis{ kFaces[face] };
				const Vector3f back{ -basis.forward.GetX(), -basis.forward.GetY(), -basis.forward.GetZ() };
				const Matrix44f viewProj{ proj * MakeLightView(basis.right, basis.up, back, position) };
				const MeshletCullOutputs meshletCull{ addMeshletCull(viewProj, position, basis.forward, pointLodScale, /*pancake=*/false) };
				const rhi::GpuVirtualAddress viewConstants{ AllocateShadowViewConstants(_device, viewProj) };

				rhi::TextureDesc distanceDesc{};
				distanceDesc.width = _settings.pointResolution;
				distanceDesc.height = _settings.pointResolution;
				distanceDesc.format = rhi::TextureFormat::R16_Float;
				distanceDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				const RGTextureHandle distanceMap{ graph.CreateTexture(u8"PointShadowFace", distanceDesc) };

				rhi::TextureDesc depthDesc{};
				depthDesc.width = _settings.pointResolution;
				depthDesc.height = _settings.pointResolution;
				depthDesc.format = rhi::TextureFormat::D32_Float;
				depthDesc.usage = rhi::TextureUsage::DepthStencil;
				depthDesc.clearDepth = 1.0f;
				const RGTextureHandle faceDepth{ graph.CreateTexture(u8"PointShadowFaceDepth", depthDesc) };

				struct PointPassData
				{
					RGTextureHandle distance{};
					RGTextureHandle depth{};
					Span<const DrawPacket> packets{};
					Span<const DrawPacket> maskedPackets{}; // ShadowDistance リスト(Masked のみ)
					MeshletShadowDraw meshletDraw{};
				};
				const PointPassData& pass{ graph.AddRasterPass<PointPassData>(
					u8"PointShadowFace",
					[&](RasterPassBuilder& builder, PointPassData& passData)
					{
						// クリア=1(最遠)。ジオメトリ無しの方向は「遮蔽なし」に落ちる。
						passData.distance = builder.UseColorTarget(graph.CreateRTV(distanceMap), rhi::RenderTargetAction::Clear_Store,
							LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f });
						passData.depth = builder.UseDepthTarget(graph.CreateDSV(faceDepth), rhi::DepthStencilTargetAction::Clear_DontStore, 1.0f);
						passData.packets = packets;
						passData.maskedPackets = maskedDistancePackets;
						if (meshlet != nullptr && meshletCull.capacity > 0)
						{
							passData.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene, meshletCull,
								RGBufferHandle{}, 0u, meshlet->material);
						}
					},
					[device = &_device, pipelines = _distancePipelines, viewConstants,
						meshletShadow = meshlet != nullptr ? meshlet->shadowPass : nullptr, viewProj,
						lightX = position.GetX(), lightY = position.GetY(), lightZ = position.GetZ(), invRange = 1.0f / range](
						const RenderGraphRegistry& registry, const PointPassData& passData, rhi::CommandContext& commandContext)
					{
						localshadowgen::gShadowDistanceCB constants{};
						constants.lightPosition = Vector3f{ lightX, lightY, lightZ };
						constants.invRange = invRange;
						commandContext.SetPipeline(pipelines.Get(ShadowCullVariant::SingleSided));
						SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstants);
						UploadPassConstants(*device, commandContext, constants);
						// ShadowDepth リストの Masked packet(depth-only PSO)はターゲット構成が合わないので
						// スキップし、Masked は専用 ShadowDistance リスト(距離出力+マスク discard の
						// per-material PSO。無効 = 共通 PSO で不透明縮退)で描く。b1/b2 は root CBV =
						// PSO 差し替えを跨いで保持される。
						ExecuteShadowPackets(commandContext, pipelines, passData.packets, ShadowPacketMode::SkipMasked);
						ExecuteShadowPackets(commandContext, pipelines, passData.maskedPackets, ShadowPacketMode::HonorMasked);
						if (meshletShadow != nullptr)
						{
							meshletShadow->ExecuteDistance(registry, passData.meshletDraw, commandContext, viewProj,
								Vector3f{ lightX, lightY, lightZ }, invRange);
						}
					}) };
				output.pointMaps[face] = pass.distance;
			}
			output.pointEnabled = true;
		}

		return output;
	}
}
