#include "FarTerrainShadowRenderer.h"
#include "ShadowCascadeFit.h"
#include "ShadowDrawSupport.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Containers/Span.h>
#include <algorithm>
#include <cmath>
#include <vector>

// 遠景影の push 定数ミラー(Passes/FarTerrainShadow.slang の FarTerrainShadowConstants)。
#include <Passes/FarTerrainShadow.VsFarTerrainShadow.g.h>

namespace zen
{
	namespace fargen = generated::targets::windows_dx12;

	namespace
	{
		/** 描く格子の quad 数(一辺)。257 サンプルのノードを 2 サンプル置きに読む = 128 quad × 6 頂点 / ノード。 */
		constexpr uint32_t kFarShadowQuadsPerSide{ 128 };
		constexpr uint32_t kFarShadowSampleStep{ kTerrainRenderQuadsPerNode / kFarShadowQuadsPerSide };
		static_assert(kFarShadowSampleStep * kFarShadowQuadsPerSide == kTerrainRenderQuadsPerNode);
		/**
		* 格子 1 quad の最小幅(遠景のテクセル何個ぶんか)。1 テクセル前後の quad は三角形が 1 画素級になり、ラスタライズの
		* 効率が極端に落ちる(2026-10-07、RTX 3070・PL_DistantShadows: quad 1.9 テクセル = 0.371ms → 3.8 テクセル = 0.035ms。
		* 影の見た目の差は画面の 0.004%)。テクセルより細かい格子は影の解像度にも寄与しない。
		*/
		constexpr float kFarShadowMinQuadTexels{ 2.0f };

		/** 1 ノードぶんの描画(push 定数 + 頂点数)。 */
		struct FarShadowNodeDraw final
		{
			fargen::FarTerrainShadowConstantsCB constants{};
		};
	}

	FarTerrainShadowRenderer::FarTerrainShadowRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _psoCache{ psoCache }
		, _shaders{ shaders }
	{
	}

	FarTerrainShadowRenderer::~FarTerrainShadowRenderer() = default;

	void FarTerrainShadowRenderer::EnsurePipeline()
	{
		if (_pipeline.IsValid() && _pipelineDepthBias == _settings.depthBias && _pipelineSlopeBias == _settings.slopeScaledDepthBias)
		{
			return;
		}
		// depth-only。地形は両面(格子のワインディングを気にしない)、パンケーキング(depthClipEnable=false)、
		// slope-scaled バイアスはラスタで掛ける(標準 Z なので正)。PSO は PsoCache が同一記述を 1 つに畳む。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = _shaders.GetBytecode("Passes.FarTerrainShadow", "VsFarTerrainShadow");
		desc.pixelShader = _shaders.GetBytecode("Passes.FarTerrainShadow", "PsFarTerrainShadow");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.raster.depthClipEnable = false;
		desc.raster.depthBias = _settings.depthBias;
		desc.raster.slopeScaledDepthBias = _settings.slopeScaledDepthBias;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Less; // 標準 Z(クリア=1)
		desc.numColorTargets = 0;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"FarTerrainShadowPipeline";
		_pipeline = _psoCache.GetOrCreate(desc);
		_pipelineDepthBias = _settings.depthBias;
		_pipelineSlopeBias = _settings.slopeScaledDepthBias;
	}

	FarShadowOutput FarTerrainShadowRenderer::AddPass(RenderGraph& graph, const TerrainFeature& terrain,
		const Vector3f& cameraPosition, const Vector3f& lightDirection)
	{
		FarShadowOutput output{};
		if (terrain.IsEmpty() || _settings.distance <= 0.0f)
		{
			return output;
		}

		// ---- 地形の高さ範囲(ワールド Y。全インスタンスの和)。 ----
		float terrainMinY{ 1e30f };
		float terrainMaxY{ -1e30f };
		terrain.ForEachInstance([&](const TerrainInstance& instance)
		{
			const TerrainRenderResource& resource{ *instance.terrain };
			const float originY{ resource.Origin().GetY() + instance.transform.GetColumn(3).GetY() };
			for (const TerrainNodeRenderResource& node : resource.Nodes())
			{
				if (node.lod != 0)
				{
					// LOD0 だけで全体の範囲を取る。粗い段は点サンプルの間引き(TerrainBuild の Decimate)で、子の極値を
					// 含まない = ルート段の min/max は細い稜線・谷を落とす(キャスタ延長・深度範囲の過小評価になる。Codex 指摘)。
					continue;
				}
				terrainMinY = (std::min)(terrainMinY, originY + node.minHeight);
				terrainMaxY = (std::max)(terrainMaxY, originY + node.maxHeight);
			}
		});
		if (terrainMinY > terrainMaxY)
		{
			return output;
		}

		// ---- フィット(純関数)。 ----
		FarShadowFitParams fitParams{};
		fitParams.cameraPosition = cameraPosition;
		fitParams.lightDirection = lightDirection;
		fitParams.farDistance = _settings.distance;
		fitParams.terrainMinY = terrainMinY;
		fitParams.terrainMaxY = terrainMaxY;
		fitParams.receiverHeightMargin = _settings.receiverHeightMargin;
		fitParams.casterReach = _settings.casterReach;
		fitParams.resolution = _settings.resolution;
		const FarShadowFitOutput fit{ FitFarShadow(fitParams) };
		if (!fit.valid)
		{
			return output;
		}

		// ---- キャスタ収集: 受光箱 + 太陽側への延長(XZ)と交わるノードを、テクセルに見合う LOD で選ぶ。 ----
		// キャスタ箱の XZ = 受光箱 ∪(受光箱 + reachDir × reach)の AABB。
		const float r{ _settings.distance };
		float boxMinX{ cameraPosition.GetX() - r }, boxMaxX{ cameraPosition.GetX() + r };
		float boxMinZ{ cameraPosition.GetZ() - r }, boxMaxZ{ cameraPosition.GetZ() + r };
		{
			const float dx{ fit.casterReachDirXZ.GetX() * fit.casterReachXZ };
			const float dz{ fit.casterReachDirXZ.GetZ() * fit.casterReachXZ };
			boxMinX = (std::min)(boxMinX, boxMinX + dx);
			boxMaxX = (std::max)(boxMaxX, boxMaxX + dx);
			boxMinZ = (std::min)(boxMinZ, boxMinZ + dz);
			boxMaxZ = (std::max)(boxMaxZ, boxMaxZ + dz);
		}

		std::vector<FarShadowNodeDraw> draws{};
		terrain.ForEachInstance([&](const TerrainInstance& instance)
		{
			const TerrainRenderResource& resource{ *instance.terrain };
			const Vector4f translation{ instance.transform.GetColumn(3) };
			const float originX{ resource.Origin().GetX() + translation.GetX() };
			const float originY{ resource.Origin().GetY() + translation.GetY() };
			const float originZ{ resource.Origin().GetZ() + translation.GetZ() };
			// 格子 1 quad のワールド幅 = ノードのサンプル間隔 × step。これが kFarShadowMinQuadTexels テクセル以上になる
			// 最も細かい LOD を選ぶ(1 画素級の三角形を作らない)。上限はルート段。
			uint32_t lod{ 0 };
			while (lod + 1 < resource.LodCount()
				&& resource.SampleSpacing() * static_cast<float>(1u << lod) * static_cast<float>(kFarShadowSampleStep)
					< fit.texelWorldSize * kFarShadowMinQuadTexels)
			{
				++lod;
			}
			const float nodeSize{ resource.SectorSizeMeters() * static_cast<float>(1u << lod) };
			const float spacing{ resource.SampleSpacing() * static_cast<float>(1u << lod) };
			for (const TerrainNodeRenderResource& node : resource.Nodes())
			{
				if (node.lod != lod || node.heightSrv == 0xFFFFFFFFu)
				{
					continue;
				}
				const float nodeMinX{ originX + static_cast<float>(node.gridX) * nodeSize };
				const float nodeMinZ{ originZ + static_cast<float>(node.gridZ) * nodeSize };
				if (nodeMinX > boxMaxX || nodeMinX + nodeSize < boxMinX || nodeMinZ > boxMaxZ || nodeMinZ + nodeSize < boxMinZ)
				{
					continue;
				}
				// 実データのある quad 数(TerrainFeature の頂点生成と同じ式。端の粗ノードは子象限が欠ける)。
				const auto validQuads{ [&](const int32_t grid, const uint32_t sectors) -> uint32_t {
					const uint32_t span{ 1u << lod };
					const uint32_t used{ static_cast<uint32_t>(grid) * span };
					const uint32_t valid{ used < sectors ? (std::min)(span, sectors - used) : 1u };
					return valid * (kTerrainRenderQuadsPerNode >> lod);
				} };
				FarShadowNodeDraw draw{};
				draw.constants.gHeightSrv = node.heightSrv;
				draw.constants.gMaterialIdSrv = node.materialIdSrv;
				draw.constants.gValidQuadsX = validQuads(node.gridX, resource.SectorsX());
				draw.constants.gValidQuadsZ = validQuads(node.gridZ, resource.SectorsZ());
				draw.constants.gOriginX = nodeMinX;
				draw.constants.gOriginZ = nodeMinZ;
				draw.constants.gSampleSpacing = spacing;
				draw.constants.gHeightOffset = originY + resource.HeightOffset();
				draw.constants.gHeightScale = resource.HeightScale();
				draw.constants.gQuadsPerSide = kFarShadowQuadsPerSide;
				draw.constants.gSampleStep = kFarShadowSampleStep;
				draw.constants.gSamplesPerNode = kTerrainRenderSamplesPerNode;
				draws.push_back(draw);
			}
		});
		if (draws.empty())
		{
			return output;
		}

		EnsurePipeline();
		const rhi::GpuVirtualAddress viewConstants{ AllocateShadowViewConstants(_device, fit.viewProj) };

		rhi::TextureDesc depthDesc{};
		depthDesc.width = _settings.resolution;
		depthDesc.height = _settings.resolution;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 1.0f; // 標準 Z: far=1 でクリア
		const RGTextureHandle shadowMap{ graph.CreateTexture(u8"FarTerrainShadow", depthDesc) };

		// push 定数の列はグラフのフレームメモリへ(実行時まで生存。PassData の Span で運ぶ)。
		const Span<FarShadowNodeDraw> drawList{ graph.AllocateFrameArray<FarShadowNodeDraw>(draws.size()) };
		std::copy(draws.begin(), draws.end(), drawList.data());

		struct FarShadowPassData
		{
			RGTextureHandle depth{};
			Span<const FarShadowNodeDraw> draws{};
		};
		const FarShadowPassData& pass{ graph.AddRasterPass<FarShadowPassData>(
			u8"FarTerrainShadow",
			[&](RasterPassBuilder& builder, FarShadowPassData& passData)
			{
				passData.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
				passData.draws = Span<const FarShadowNodeDraw>{ drawList.data(), drawList.size() };
			},
			[pipeline = _pipeline, viewConstants](
				const RenderGraphRegistry&, const FarShadowPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstants); // b1 = 遠景のライト viewProj
				for (const FarShadowNodeDraw& draw : passData.draws)
				{
					commandContext.SetPushConstants(draw.constants);
					commandContext.Draw(kFarShadowQuadsPerSide * kFarShadowQuadsPerSide * 6u);
				}
			}) };

		output.map = pass.depth;
		output.viewProj = fit.viewProj;
		output.texelWorldSize = fit.texelWorldSize;
		output.distance = _settings.distance;
		output.normalBiasWorld = fit.texelWorldSize * _settings.normalBiasScale;
		output.resolution = _settings.resolution;
		output.nodeCount = static_cast<uint32_t>(draws.size());
		output.valid = true;
		return output;
	}
}
