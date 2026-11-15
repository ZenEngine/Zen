#include "PipelineSteps.h"
#include "PipelineCommon.h"
#include "FrameBlackboardTypes.h"
#include "../Hair/HairSunShadowPass.h"
#include "../Hair/HairDensityPass.h"

#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/HairFeature.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		CVarInt GCVarHairShadow(u8"r.Hair.Shadow", 1, u8"髪が落とす太陽の影(層付きシャドウタイル): 0=Off 1=On");
		CVarInt GCVarHairShadowTileSize(u8"r.Hair.Shadow.TileSize", 256,
			u8"髪の影のタイルの一辺(テクセル)。頭(0.3m)で 1 テクセル 約 1.2mm = 毛の間隔より粗い(テクセルに数本が入る粒度で使う)");
		CVarInt GCVarHairShadowMaxTiles(u8"r.Hair.Shadow.MaxTiles", 8, u8"髪の影のタイル数の上限(1 フレーム。あふれたインスタンスは影なし)");
		CVarFloat GCVarHairShadowOpacity(u8"r.Hair.Shadow.Opacity", 0.6f, u8"髪の影: 幅 1 テクセルの毛 1 本の不透明度");
		CVarFloat GCVarHairShadowLayerDepth(u8"r.Hair.Shadow.LayerDepth", 0.125f,
			u8"髪の影: 層 0 の厚み(境界球の半径に対する割合。層の境界は × 1, 2, 4, 8)");
	}

	void AddHairShadows(RenderFrame& frame, rhi::Device& rhiDevice, HairSunShadowPass& pass, HairDensityPass& densityPass)
	{
		const FrameLightInputs& lightInputs{ frame.blackboard.Get<FrameLightInputs>() };
		FrameHairShadowMaps& product{ frame.blackboard.Create<FrameHairShadowMaps>() };
		if (frame.scene == nullptr || GCVarHairShadow.Get() == 0 || !pass.IsValid() || lightInputs.directionalLights == nullptr)
		{
			return;
		}
		GpuDirectionalLight sun{};
		if (!lightInputs.directionalLights->TryGetFirstLight(sun) || frame.scene->GetHairFeature().InstanceCount() == 0)
		{
			return;
		}
		std::vector<HairInstanceView> instances{};
		frame.scene->GetHairFeature().CollectInstances(instances);
		if (instances.empty())
		{
			return;
		}

		RenderGraph& graph{ frame.graph };
		constexpr rhi::PipelineAccess kGroomAccess{ rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
		// 成果に載せられるグルームは上限あり(POD)。それを超えるインスタンスは影を作らない(Hair 段は自分で import する)。
		const auto importGroom = [&](const HairInstanceView& instance) -> const FrameHairShadowMaps::ImportedGroom*
		{
			for (uint32_t i{ 0 }; i < product.groomCount; ++i)
			{
				if (product.grooms[i].groom == instance.groom)
				{
					return &product.grooms[i];
				}
			}
			if (product.groomCount >= FrameHairShadowMaps::kMaxImportedGrooms)
			{
				return nullptr;
			}
			FrameHairShadowMaps::ImportedGroom& entry{ product.grooms[product.groomCount++] };
			entry.groom = instance.groom;
			entry.points = graph.ImportBuffer(u8"HairGroomPoints", instance.points, rhiDevice.GetBufferDesc(instance.points), kGroomAccess, kGroomAccess);
			entry.strands = graph.ImportBuffer(u8"HairGroomStrands", instance.strands, rhiDevice.GetBufferDesc(instance.strands), kGroomAccess, kGroomAccess);
			entry.clusters = graph.ImportBuffer(u8"HairGroomClusters", instance.clusters, rhiDevice.GetBufferDesc(instance.clusters), kGroomAccess, kGroomAccess);
			// 密度ボリューム: 最初に使うフレームに作り(ローカル空間 = 剛体なら不変)、以後は読むだけ。
			if (instance.density.IsValid())
			{
				const rhi::PipelineAccess densityAccess{ instance.densityBuilt ? kGroomAccess : rhi::PipelineAccess::Undefined };
				entry.density = graph.ImportTexture(u8"HairGroomDensity", instance.density, rhiDevice.GetTextureDesc(instance.density),
					densityAccess, kGroomAccess);
				if (!instance.densityBuilt && densityPass.IsValid())
				{
					HairDensityInputs density{};
					density.points = entry.points;
					density.strands = entry.strands;
					density.clusters = entry.clusters;
					density.volume = entry.density;
					density.strandCount = instance.strandCount;
					density.maxRadius = instance.maxRadius;
					density.widthScale = instance.desc.widthScale;
					std::memcpy(density.boundsMin, instance.boundsMin, sizeof(density.boundsMin));
					std::memcpy(density.boundsMax, instance.boundsMax, sizeof(density.boundsMax));
					densityPass.AddPass(graph, density, HairFeature::kDensityResolution);
					frame.scene->GetHairFeature().MarkDensityBuilt(instance.groom);
				}
			}
			return &entry;
		};

		// 画面上の大きさが大きい順(上限で切るのは後ろ)。
		struct Candidate final
		{
			HairSunShadowInstance instance{};
			float projectedDiameter{ 0.0f };
		};
		std::vector<Candidate> candidates{};
		candidates.reserve(instances.size());
		for (const HairInstanceView& instance : instances)
		{
			const FrameHairShadowMaps::ImportedGroom* groom{ importGroom(instance) };
			if (groom == nullptr)
			{
				continue;
			}
			Candidate candidate{};
			candidate.instance.instance = instance.handle;
			candidate.instance.points = groom->points;
			candidate.instance.strands = groom->strands;
			candidate.instance.clusters = groom->clusters;
			candidate.instance.strandCount = instance.strandCount;
			candidate.instance.maxRadius = instance.maxRadius;
			candidate.instance.widthScale = instance.desc.widthScale;
			candidate.instance.lodKeep = 1.0f;
			candidate.instance.localToWorld = instance.desc.localToWorld;
			ComputeHairInstanceBoundingSphere(instance, candidate.instance.centerWs, candidate.instance.radiusWs);
			candidate.instance.strength = instance.desc.shadowStrength;
			candidate.projectedDiameter = HairInstanceProjectedDiameter(frame.view, instance);
			candidates.push_back(candidate);
		}
		std::stable_sort(candidates.begin(), candidates.end(),
			[](const Candidate& a, const Candidate& b) { return a.projectedDiameter > b.projectedDiameter; });
		std::vector<HairSunShadowInstance> shadowInstances{};
		shadowInstances.reserve(candidates.size());
		for (const Candidate& candidate : candidates)
		{
			if (candidate.instance.strength > 0.0f)
			{
				shadowInstances.push_back(candidate.instance);
			}
		}

		HairSunShadowSettings settings{};
		settings.tileSize = static_cast<uint32_t>(std::clamp(GCVarHairShadowTileSize.Get(), 64, 2048));
		settings.maxTiles = static_cast<uint32_t>(std::clamp(GCVarHairShadowMaxTiles.Get(), 0, 16));
		settings.opacity = std::clamp(GCVarHairShadowOpacity.Get(), 0.0f, 1.0f);
		settings.layerDepthScale = (std::max)(GCVarHairShadowLayerDepth.Get(), 1.0e-3f);
		product.shadow = pass.AddPass(graph, Span<const HairSunShadowInstance>{ shadowInstances.data(), shadowInstances.size() },
			Vector3f{ sun.direction[0], sun.direction[1], sun.direction[2] }, settings);
	}
}
