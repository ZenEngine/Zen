#include "HairSunShadowPass.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/HairShadow.CsHairShadowDepth.g.h>

namespace zen
{
	namespace hairgen = generated::targets::windows_dx12;

	HairSunShadowPass::HairSunShadowPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makePipeline = [&](const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.HairShadow", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = makePipeline("CsHairShadowClear", u8"HairShadowClearPipeline");
		_depthPipeline = makePipeline("CsHairShadowDepth", u8"HairShadowDepthPipeline");
		_layersPipeline = makePipeline("CsHairShadowLayers", u8"HairShadowLayersPipeline");
		_resolvePipeline = makePipeline("CsHairShadowResolve", u8"HairShadowResolvePipeline");
	}

	HairSunShadowPass::~HairSunShadowPass()
	{
	}

	HairShadowOutput HairSunShadowPass::AddPass(RenderGraph& graph, const Span<const HairSunShadowInstance> instances,
		const Vector3f& sunDirection, const HairSunShadowSettings& settings)
	{
		HairShadowOutput output{};
		const uint32_t tileCount{ static_cast<uint32_t>((std::min)(instances.size(), static_cast<size_t>((std::min)(settings.maxTiles, 16u)))) };
		output.droppedInstances = static_cast<uint32_t>(instances.size()) - tileCount;
		if (tileCount == 0 || !IsValid())
		{
			return output;
		}
		const uint32_t tileSize{ (std::max)(settings.tileSize, 16u) };

		// 太陽の向きの正規直交基底(w = 光の進行方向)。
		const float dirLength{ std::sqrt(sunDirection.GetX() * sunDirection.GetX() + sunDirection.GetY() * sunDirection.GetY()
			+ sunDirection.GetZ() * sunDirection.GetZ()) };
		if (dirLength < 1.0e-6f)
		{
			return output;
		}
		const float w[3]{ sunDirection.GetX() / dirLength, sunDirection.GetY() / dirLength, sunDirection.GetZ() / dirLength };
		const float up[3]{ std::abs(w[1]) < 0.9f ? 0.0f : 1.0f, std::abs(w[1]) < 0.9f ? 1.0f : 0.0f, 0.0f };
		float u[3]{ w[1] * up[2] - w[2] * up[1], w[2] * up[0] - w[0] * up[2], w[0] * up[1] - w[1] * up[0] };
		const float uLength{ std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]) };
		for (float& value : u) { value /= uLength; }
		const float v[3]{ w[1] * u[2] - w[2] * u[1], w[2] * u[0] - w[0] * u[2], w[0] * u[1] - w[1] * u[0] };

		// アトラス: タイルを横に並べる。
		const uint32_t atlasWidth{ tileSize * tileCount };
		const uint32_t atlasHeight{ tileSize };
		rhi::TextureDesc depthDesc{};
		depthDesc.width = atlasWidth;
		depthDesc.height = atlasHeight;
		depthDesc.format = rhi::TextureFormat::R32_Float;
		depthDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		output.depthAtlas = graph.CreateTexture(u8"HairShadowDepth", depthDesc);
		rhi::TextureDesc layersDesc{ depthDesc };
		layersDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		output.layersAtlas = graph.CreateTexture(u8"HairShadowLayers", layersDesc);

		// タイルの表(受ける側へ。一時割り当て = このフレームの間だけ)。
		const rhi::TransientAllocation tableAllocation{ _device.AllocateTransient(sizeof(HairShadowTileGpu) * tileCount, 16) };
		HairShadowTileGpu* const table{ static_cast<HairShadowTileGpu*>(tableAllocation.cpuAddress) };
		output.tilesSrv = tableAllocation.srvIndex;
		output.tilesOffsetBytes = tableAllocation.offsetInBytes;
		output.tileCount = tileCount;
		output.strandOpacity = settings.opacity;
		output.valid = true;

		const uint64_t texelCount{ static_cast<uint64_t>(tileSize) * tileSize };
		for (uint32_t t{ 0 }; t < tileCount; ++t)
		{
			const HairSunShadowInstance& instance{ instances[t] };
			const float radius{ (std::max)(instance.radiusWs, 1.0e-3f) };
			const float extent{ 2.0f * radius };
			// 原点 = 球の中心 − (u + v + w) × 半径(u = v = 0・深度 0 の角)。
			const float origin[3]{
				instance.centerWs.GetX() - (u[0] + v[0] + w[0]) * radius,
				instance.centerWs.GetY() - (u[1] + v[1] + w[1]) * radius,
				instance.centerWs.GetZ() - (u[2] + v[2] + w[2]) * radius };

			HairShadowTileGpu& tile{ table[t] };
			std::memcpy(tile.origin, origin, sizeof(origin));
			tile.invExtentWs = 1.0f / extent;
			std::memcpy(tile.axisU, u, sizeof(u));
			tile.layerDepthWs = radius * (std::max)(settings.layerDepthScale, 1.0e-3f);
			std::memcpy(tile.axisV, v, sizeof(v));
			tile.strength = std::clamp(instance.strength, 0.0f, 1.0f);
			std::memcpy(tile.axisW, w, sizeof(w));
			tile.instance = instance.instance;
			tile.atlasUvOffset[0] = static_cast<float>(t) / static_cast<float>(tileCount);
			tile.atlasUvOffset[1] = 0.0f;
			tile.atlasUvScale[0] = 1.0f / static_cast<float>(tileCount);
			tile.atlasUvScale[1] = 1.0f;
			tile.atlasTexelSize[0] = 1.0f / static_cast<float>(atlasWidth);
			tile.atlasTexelSize[1] = 1.0f / static_cast<float>(atlasHeight);

			rhi::BufferDesc depthBufferDesc{};
			depthBufferDesc.sizeInBytes = texelCount * 4;
			depthBufferDesc.usage = rhi::BufferUsage::UnorderedAccess;
			depthBufferDesc.memory = rhi::MemoryAccess::GpuOnly;
			const RGBufferHandle depthBuffer{ graph.CreateBuffer(u8"HairShadowTileDepth", depthBufferDesc) };
			rhi::BufferDesc layersBufferDesc{ depthBufferDesc };
			layersBufferDesc.sizeInBytes = texelCount * 16;
			const RGBufferHandle layersBuffer{ graph.CreateBuffer(u8"HairShadowTileLayers", layersBufferDesc) };

			hairgen::gHairShadowCB base{};
			base.localToWorld = instance.localToWorld;
			std::memcpy(&base.tileOrigin, origin, sizeof(origin));
			base.invExtentWs = 1.0f / extent;
			std::memcpy(&base.axisU, u, sizeof(u));
			base.layerDepthWs = tile.layerDepthWs;
			std::memcpy(&base.axisV, v, sizeof(v));
			base.opacity = settings.opacity;
			std::memcpy(&base.axisW, w, sizeof(w));
			base.texelWs = extent / static_cast<float>(tileSize);
			base.strandCount = instance.strandCount;
			base.tileSize = tileSize;
			base.atlasOffsetX = t * tileSize;
			base.atlasOffsetY = 0;
			base.maxRadius = instance.maxRadius;
			base.widthScale = instance.widthScale;
			base.lodKeep = instance.lodKeep;

			struct StageData
			{
				RGBufferReadAccess points{};
				RGBufferReadAccess strands{};
				RGBufferReadAccess clusters{};
				RGBufferWriteAccess depth{};
				RGBufferWriteAccess layers{};
				RGTextureUAV depthAtlas{};
				RGTextureUAV layersAtlas{};
			};
			enum class Stage : uint8_t { Clear, Depth, Layers, Resolve };
			const auto addStage = [&](const char8_t* name, const rhi::PipelineHandle pipeline, const Stage stage,
				const uint32_t groupsX, const uint32_t groupsY)
			{
				(void)graph.AddComputePass<StageData>(name,
					[&](ComputePassBuilder& builder, StageData& data)
					{
						const bool first{ stage == Stage::Clear };
						data.depth = first ? builder.Write(depthBuffer, rhi::PipelineAccess::UavCompute)
							: builder.ReadWrite(depthBuffer, rhi::PipelineAccess::UavCompute);
						data.layers = first ? builder.Write(layersBuffer, rhi::PipelineAccess::UavCompute)
							: builder.ReadWrite(layersBuffer, rhi::PipelineAccess::UavCompute);
						if (stage == Stage::Depth || stage == Stage::Layers)
						{
							data.points = builder.Read(instance.points, rhi::PipelineAccess::SrvCompute);
							data.strands = builder.Read(instance.strands, rhi::PipelineAccess::SrvCompute);
							data.clusters = builder.Read(instance.clusters, rhi::PipelineAccess::SrvCompute);
						}
						if (stage == Stage::Resolve)
						{
							// 2 枚目以降のタイルは同じアトラスへ書き足す(前のタイルの書き込みの後)。
							data.depthAtlas = t == 0 ? builder.Write(graph.CreateUAV(output.depthAtlas)) : builder.ReadWrite(graph.CreateUAV(output.depthAtlas));
							data.layersAtlas = t == 0 ? builder.Write(graph.CreateUAV(output.layersAtlas)) : builder.ReadWrite(graph.CreateUAV(output.layersAtlas));
						}
					},
					[device = &_device, pipeline, base, groupsX, groupsY](
						const RenderGraphRegistry& registry, const StageData& data, rhi::CommandContext& ctx)
					{
						hairgen::gHairShadowCB constants{ base };
						// ゼロ初期化は有効 index 0 なので、使わない添字も必ず無効で明示する。
						constants.pointsSrv = data.points.IsValid() ? registry.GetSrvIndex(data.points) : rhi::InvalidBindlessIndex;
						constants.strandsSrv = data.strands.IsValid() ? registry.GetSrvIndex(data.strands) : rhi::InvalidBindlessIndex;
						constants.clustersSrv = data.clusters.IsValid() ? registry.GetSrvIndex(data.clusters) : rhi::InvalidBindlessIndex;
						constants.depthUav = registry.GetUavIndex(data.depth);
						constants.layersUav = registry.GetUavIndex(data.layers);
						constants.depthAtlasUav = data.depthAtlas.IsValid() ? registry.GetUavIndex(data.depthAtlas) : rhi::InvalidBindlessIndex;
						constants.layersAtlasUav = data.layersAtlas.IsValid() ? registry.GetUavIndex(data.layersAtlas) : rhi::InvalidBindlessIndex;
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(groupsX, groupsY, 1);
					});
			};
			const uint32_t strandGroups{ (std::max)((instance.strandCount + 63) / 64, 1u) };
			addStage(u8"HairShadow.Clear", _clearPipeline, Stage::Clear, static_cast<uint32_t>((texelCount + 255) / 256), 1);
			addStage(u8"HairShadow.Depth", _depthPipeline, Stage::Depth, strandGroups, 1);
			addStage(u8"HairShadow.Layers", _layersPipeline, Stage::Layers, strandGroups, 1);
			addStage(u8"HairShadow.Resolve", _resolvePipeline, Stage::Resolve, (tileSize + 15) / 16, (tileSize + 15) / 16);
		}
		return output;
	}
}
