#include "ClusteredLightCulling.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
// 生成ミラー(gClusterCB)。レイアウトは .g.h の static_assert が保証。手書き複製は禁止。
#include <Passes/ClusteredLighting.CsCullLights.g.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	namespace
	{
		using ClusterConstants = generated::targets::windows_dx12::gClusterCB;

		// froxel グリッドのチューニング(ロックフリー読みで毎フレーム参照)。
		static CVarInt GCVarClusterTileSize(u8"r.Clustered.TileSize", 64, u8"クラスタのタイル辺(px)");
		static CVarInt GCVarClusterZSlices(u8"r.Clustered.ZSlices", 24, u8"クラスタの Z スライス数");
		static CVarInt GCVarClusterMaxLights(u8"r.Clustered.MaxLightsPerCluster", 128,
			u8"1 クラスタあたり最大ポイントライト数(超過分はドロップ)");
		static CVarFloat GCVarClusterMaxDistance(u8"r.Clustered.MaxDistance", 1000.0f,
			u8"クラスタ遠方距離(reverse-Z 無限遠のため有限値。これ以遠は最終スライスへクランプ)");
	}

	ClusteredLightCulling::ClusteredLightCulling(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.ClusteredLighting", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_buildPipeline = makeComputePipeline("CsBuildClusters", u8"ClusterBuildPipeline");
		_cullPipeline = makeComputePipeline("CsCullLights", u8"ClusterCullPipeline");
	}

	ClusteredLightCulling::~ClusteredLightCulling()
	{
	}

	ClusteredLightGrid ClusteredLightCulling::AddPasses(RenderGraph& graph, const RenderView& view, const RenderScene& scene)
	{
		const PointLightFeature& pointLights{ scene.GetPointLightFeature() };
		const uint32_t pointLightCount{ pointLights.LightCount() };
		const SpotLightFeature& spotLights{ scene.GetSpotLightFeature() };
		const uint32_t spotLightCount{ spotLights.LightCount() };
		const ReflectionProbeFeature& reflectionProbes{ scene.GetReflectionProbeFeature() };
		const uint32_t reflectionProbeCount{ reflectionProbes.ProbeCount() };
		constexpr uint32_t kMaxProbesPerCluster{ 8 };

		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		const uint32_t tileSize{ static_cast<uint32_t>((std::max)(GCVarClusterTileSize.Get(), 8)) };
		const uint32_t gridX{ (width + tileSize - 1) / tileSize };
		const uint32_t gridY{ (height + tileSize - 1) / tileSize };
		const uint32_t gridZ{ static_cast<uint32_t>(std::clamp(GCVarClusterZSlices.Get(), 1, 64)) };
		const uint32_t maxLights{ static_cast<uint32_t>(std::clamp(GCVarClusterMaxLights.Get(), 1, 1024)) };
		const uint32_t clusterCount{ gridX * gridY * gridZ };
		const float zNear{ (std::max)(view.NearPlane(), 1.0e-3f) };
		const float zFar{ (std::max)(GCVarClusterMaxDistance.Get(), zNear + 1.0f) };

		ClusteredLightGrid result{};
		result.gridX = gridX;
		result.gridY = gridY;
		result.gridZ = gridZ;
		result.tileSizePx = tileSize;
		result.maxLightsPerCluster = maxLights;
		result.screenWidth = width;
		result.screenHeight = height;
		result.zNear = zNear;
		result.zFar = zFar;

		// ローカルライトもプローブも無し / クラスタ無しはブルート経路へ(パスも積まない)。
		if ((pointLightCount == 0 && spotLightCount == 0 && reflectionProbeCount == 0) || clusterCount == 0)
		{
			return result;
		}

		// ---- トランジェントの生バッファ(raw SRV/UAV)。毎フレーム再構築(AABB キャッシュはフェーズ2)。 ----
		const auto makeRawBuffer = [&](const char8_t* name, uint64_t bytes) -> RGBufferHandle
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = bytes;
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = name;
			return graph.CreateBuffer(name, desc);
		};
		const RGBufferHandle clusterAabb{ makeRawBuffer(u8"ClusterAabb", static_cast<uint64_t>(clusterCount) * 32) };
		const RGBufferHandle clusterLightCount{ makeRawBuffer(u8"ClusterLightCount", static_cast<uint64_t>(clusterCount) * 4) };
		const RGBufferHandle clusterLightIndices{
			makeRawBuffer(u8"ClusterLightIndices", static_cast<uint64_t>(clusterCount) * maxLights * 4) };
		// プローブのクラスタリスト(プローブ 0 個ならバッファも作らない=カリング CS も書かない)。
		RGBufferHandle clusterProbeCount{};
		RGBufferHandle clusterProbeIndices{};
		if (reflectionProbeCount > 0)
		{
			clusterProbeCount = makeRawBuffer(u8"ClusterProbeCount", static_cast<uint64_t>(clusterCount) * 4);
			clusterProbeIndices = makeRawBuffer(u8"ClusterProbeIndices",
				static_cast<uint64_t>(clusterCount) * kMaxProbesPerCluster * 4);
		}

		// パス定数の共通部(リソースインデックスは execute 時に埋める)。
		ClusterConstants base{};
		base.gridX = gridX;
		base.gridY = gridY;
		base.gridZ = gridZ;
		base.tileSizePx = tileSize;
		base.screenWidth = width;
		base.screenHeight = height;
		base.pointLightCount = pointLightCount;
		base.maxLightsPerCluster = maxLights;
		base.pointLightBufferIndex = pointLights.BufferSrv();
		base.spotLightBufferIndex = spotLights.BufferSrv();
		base.spotLightCount = spotLightCount;
		base.zNear = zNear;
		base.zFar = zFar;
		base.reflectionProbeBufferIndex = reflectionProbeCount > 0
			? reflectionProbes.ProbeBufferSrv() : rhi::InvalidBindlessIndex;
		base.reflectionProbeCount = reflectionProbeCount;
		base.maxProbesPerCluster = kMaxProbesPerCluster;
		base.invProj = view.ViewToClip().InverseFast(); // clip→view(タイル隅の逆投影)
		base.worldToView = view.WorldToView();          // world→view(ライト位置)

		// ---- パス 1: froxel AABB 構築(view 空間)。 ----
		struct BuildPassData
		{
			RGBufferWriteAccess aabb{};
		};
		graph.AddComputePass<BuildPassData>(u8"ClusterBuild",
			[&](ComputePassBuilder& builder, BuildPassData& passData)
			{
				passData.aabb = builder.Write(clusterAabb, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _buildPipeline, base, clusterCount](
				const RenderGraphRegistry& registry, const BuildPassData& passData, rhi::CommandContext& commandContext)
			{
				ClusterConstants constants{ base };
				constants.clusterAabbIndex = registry.GetUavIndex(passData.aabb);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((clusterCount + 63) / 64, 1, 1);
			});

		// ---- パス 2: ライトカリング(sphere-vs-AABB → per-cluster リスト)。 ----
		struct CullPassData
		{
			RGBufferReadAccess aabb{};
			RGBufferWriteAccess count{};
			RGBufferWriteAccess indices{};
			RGBufferWriteAccess probeCount{};
			RGBufferWriteAccess probeIndices{};
		};
		graph.AddComputePass<CullPassData>(u8"ClusterCull",
			[&](ComputePassBuilder& builder, CullPassData& passData)
			{
				passData.aabb = builder.Read(clusterAabb, rhi::PipelineAccess::SrvCompute);
				passData.count = builder.Write(clusterLightCount, rhi::PipelineAccess::UavCompute);
				passData.indices = builder.Write(clusterLightIndices, rhi::PipelineAccess::UavCompute);
				if (reflectionProbeCount > 0)
				{
					passData.probeCount = builder.Write(clusterProbeCount, rhi::PipelineAccess::UavCompute);
					passData.probeIndices = builder.Write(clusterProbeIndices, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _cullPipeline, base, clusterCount](
				const RenderGraphRegistry& registry, const CullPassData& passData, rhi::CommandContext& commandContext)
			{
				ClusterConstants constants{ base };
				constants.clusterAabbIndex = registry.GetSrvIndex(passData.aabb);
				constants.clusterLightCountIndex = registry.GetUavIndex(passData.count);
				constants.clusterLightIndicesIndex = registry.GetUavIndex(passData.indices);
				if (passData.probeCount.IsValid())
				{
					constants.clusterProbeCountIndex = registry.GetUavIndex(passData.probeCount);
					constants.clusterProbeIndicesIndex = registry.GetUavIndex(passData.probeIndices);
				}
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((clusterCount + 63) / 64, 1, 1);
			});

		result.lightCountBuffer = clusterLightCount;
		result.lightIndicesBuffer = clusterLightIndices;
		if (reflectionProbeCount > 0)
		{
			result.probeCountBuffer = clusterProbeCount;
			result.probeIndicesBuffer = clusterProbeIndices;
			result.maxProbesPerCluster = kMaxProbesPerCluster;
			result.probesValid = true;
		}
		result.valid = true;
		return result;
	}
}
