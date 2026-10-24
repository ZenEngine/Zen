#include "HairNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "../../Hair/HairProjectPass.h"
#include "../../Hair/HairLightingPass.h"
#include "../../Hair/HairRasterPass.h"
#include "../../Hair/HairCompositePass.h"
#include "../../Hair/HairThickPass.h"
#include "../../Translucency/TranslucentPass.h" // GatherTranslucentLightingInputs / kSceneColorHdrFormat

#include <ZnRenderer/HairFeature.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		CVarInt GCVarHair(u8"r.Hair", 1, u8"ストランドの髪: 0=Off 1=On");
		CVarInt GCVarHairMaxTileEntries(u8"r.Hair.MaxTileEntries", 8'000'000,
			u8"髪のラスタ: 線分番号バッファの件数の上限(× 4B)。超えるフレームは本数を間引く");
		CVarFloat GCVarHairThickWidth(u8"r.Hair.ThickWidth", 0.0f,
			u8"髪: 画面上の幅がこれ以上(画素)の線分を、不透明の四角形としてハードウェアで描く。0 = 使わない(全部ソフトウェアのラスタ)");
		CVarFloat GCVarHairLodHeight(u8"r.Hair.LodHeight", 300.0f,
			u8"髪の本数 LOD: グルームの境界球の画面上の直径(画素)がこれ以上なら全部描く。小さいほど本数を比例して減らす(下限 1/128)。0 = 減らさない");
		CVarFloat GCVarHairTransmittanceCutoff(u8"r.Hair.TransmittanceCutoff", 0.0f,
			u8"髪のラスタ: 手前からの打ち切り(画素の透過率がこれを下回ったら奥の断片を捨てる)。0 = しない(既定。計測で利得なし)");
		CVarInt GCVarHairAtomics32(u8"r.Hair.Atomics32", 0,
			u8"髪のラスタ: 1 = 64bit のアトミックが使える機種でも 32bit の経路を使う(検証用)");
		CVarInt GCVarHairCoverage(u8"r.Hair.Coverage", 0,
			u8"髪のラスタの被覆: 0 = 厳密(帯と画素の重なり面積。端と継ぎ手も厳密) 1 = 近似(1 歩 2 画素の線形の重み。約 30% 速いが輪郭が少しぼけ、端と継ぎ手は丸めない)");

		/** 境界箱を包む球の、画面上の直径(画素)の見積もり(視点に一番近い点で)。球の中に視点があれば無限大。 */
		[[nodiscard]] float ProjectedDiameter(const RenderView& view, const HairInstanceView& instance)
		{
			const Vector4f center{ instance.desc.localToWorld * Vector4f{
				(instance.boundsMin[0] + instance.boundsMax[0]) * 0.5f,
				(instance.boundsMin[1] + instance.boundsMax[1]) * 0.5f,
				(instance.boundsMin[2] + instance.boundsMax[2]) * 0.5f, 1.0f } };
			float halfDiagonalSq{ 0.0f };
			for (uint32_t axis{ 0 }; axis < 3; ++axis)
			{
				const float half{ (instance.boundsMax[axis] - instance.boundsMin[axis]) * 0.5f };
				halfDiagonalSq += half * half;
			}
			float maxScaleSq{ 0.0f };
			for (int32_t column{ 0 }; column < 3; ++column)
			{
				const Vector4f axis{ instance.desc.localToWorld.GetColumn(column) };
				maxScaleSq = (std::max)(maxScaleSq, axis.GetX() * axis.GetX() + axis.GetY() * axis.GetY() + axis.GetZ() * axis.GetZ());
			}
			const float radius{ std::sqrt(halfDiagonalSq * maxScaleSq) };
			const Vector3f camera{ view.CameraPosition() };
			const float dx{ center.GetX() - camera.GetX() };
			const float dy{ center.GetY() - camera.GetY() };
			const float dz{ center.GetZ() - camera.GetZ() };
			const float nearest{ std::sqrt(dx * dx + dy * dy + dz * dz) - radius };
			const float pixelsPerUnitAtOne{ std::abs(view.ViewToClip().GetColumn(1).GetY()) * static_cast<float>(view.Height()) * 0.5f };
			return nearest <= 1.0e-4f ? 3.0e38f : 2.0f * radius * pixelsPerUnitAtOne / nearest;
		}

		/**
		* このインスタンスの毛が画面上で取りうる最大の幅(画素)の上界。境界箱を包む球の、視点に一番近い点で見積もる
		* (球の中に視点があれば無限大)。太い毛の経路を積むかどうかの判定に使う。
		*/
		[[nodiscard]] float MaxProjectedWidth(const RenderView& view, const HairInstanceView& instance)
		{
			const Vector4f center{ instance.desc.localToWorld * Vector4f{
				(instance.boundsMin[0] + instance.boundsMax[0]) * 0.5f,
				(instance.boundsMin[1] + instance.boundsMax[1]) * 0.5f,
				(instance.boundsMin[2] + instance.boundsMax[2]) * 0.5f, 1.0f } };
			float halfDiagonalSq{ 0.0f };
			for (uint32_t axis{ 0 }; axis < 3; ++axis)
			{
				const float half{ (instance.boundsMax[axis] - instance.boundsMin[axis]) * 0.5f };
				halfDiagonalSq += half * half;
			}
			float maxScaleSq{ 0.0f };
			for (int32_t column{ 0 }; column < 3; ++column)
			{
				const Vector4f axis{ instance.desc.localToWorld.GetColumn(column) };
				maxScaleSq = (std::max)(maxScaleSq, axis.GetX() * axis.GetX() + axis.GetY() * axis.GetY() + axis.GetZ() * axis.GetZ());
			}
			const float radius{ std::sqrt(halfDiagonalSq * maxScaleSq) };
			const Vector3f camera{ view.CameraPosition() };
			const float dx{ center.GetX() - camera.GetX() };
			const float dy{ center.GetY() - camera.GetY() };
			const float dz{ center.GetZ() - camera.GetZ() };
			const float nearest{ std::sqrt(dx * dx + dy * dy + dz * dz) - radius };
			const float pixelsPerUnitAtOne{ std::abs(view.ViewToClip().GetColumn(1).GetY()) * static_cast<float>(view.Height()) * 0.5f };
			const float diameter{ 2.0f * instance.maxRadius * instance.desc.widthScale };
			return nearest <= 1.0e-4f ? 3.0e38f : diameter * pixelsPerUnitAtOne / nearest;
		}
	}

	void HairNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// Velocity(0)の後・Water(10)の前。照明資源は半透明 / 粒の照明と同じ 6 つ(無ければその項が落ちる)。
		builder.Phase(RenderPhase::BeforeTransparents, 5)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Optional<PathTracerStateProduct>()
			.Optional<ShadowMapsProduct>().Optional<LightInputsProduct>().Optional<ClusterGridProduct>().Optional<CloudShadowProduct>()
			.Optional<SunTransmittanceProduct>().Optional<ProbeBakeProduct>().Optional<HairShadowMapsProduct>()
			.Modifies<SceneColorProduct>().ModifiesIfPresent<VelocityProduct>();
	}

	HairNode::HairNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_projectPass = std::make_unique<HairProjectPass>(context.device, context.shaders, context.psoCache);
		_lightingPass = std::make_unique<HairLightingPass>(context.device, context.shaders, context.psoCache);
		_rasterPass = std::make_unique<HairRasterPass>(context.device, context.shaders, context.psoCache);

		_compositePass = std::make_unique<HairCompositePass>(context.device, context.shaders, context.psoCache);
		_thickPass = std::make_unique<HairThickPass>(context.device, context.shaders, context.psoCache);
	}

	HairNode::~HairNode()
	{
	}

	void HairNode::BuildGraph(RenderFrame& ctx)
	{
		const RGTextureHandle sceneColor{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepth{ ctx.Read<SceneDepthProduct>() };
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		if (ctx.scene == nullptr || pathTracerActive || GCVarHair.Get() == 0 || IsOrthographicView(ctx.view)
			|| !_rasterPass->IsSupported() || !_compositePass->IsValid())
		{
			return;
		}
		const HairFeature& hair{ ctx.scene->GetHairFeature() };
		if (hair.InstanceCount() == 0)
		{
			return; // 髪が無ければ何も積まない
		}
		std::vector<HairInstanceView> instances{};
		hair.CollectInstances(instances);
		if (instances.empty())
		{
			return;
		}

		RenderGraph& graph{ ctx.graph };
		const RenderView& view{ ctx.view };
		const TranslucentLightingInputs lighting{ GatherTranslucentLightingInputs(ctx) };
		HairRasterSettings rasterSettings{};
		rasterSettings.maxEntries = static_cast<uint32_t>(std::clamp(GCVarHairMaxTileEntries.Get(), 1024, 64'000'000));

		rasterSettings.force32BitAtomics = GCVarHairAtomics32.Get() != 0;
		rasterSettings.experimentFlags = GCVarHairCoverage.Get() != 0 ? HairRasterSettings::kCoverageApproximate : 0u;
		// 速度バッファがあるフレーム(TAA 等)だけ、髪の画素の速度を書く。
		const RGTextureHandle velocity{ OptionalProduct<VelocityProduct>(ctx) };
		const float thickWidth{ _thickPass->IsValid() ? GCVarHairThickWidth.Get() : 0.0f };
		const float lodHeight{ GCVarHairLodHeight.Get() };
		rasterSettings.transmittanceCutoff = (std::max)(GCVarHairTransmittanceCutoff.Get(), 0.0f);

		// 同じグルームのバッファを 1 つのグラフへ 2 回 import しない(別資源扱いになる)。HairShadow ノードが先に import していればそれを使う。
		using ImportedGroom = HairShadowMapsProduct::ImportedGroom;
		const HairShadowMapsProduct::Type hairShadowProduct{ OptionalProduct<HairShadowMapsProduct>(ctx) };
		std::vector<ImportedGroom> imported{ hairShadowProduct.grooms, hairShadowProduct.grooms + hairShadowProduct.groomCount };
		// 転送後の状態(GpuUploadManager が残す読み取り状態)で import する。
		constexpr rhi::PipelineAccess kGroomAccess{ rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
		const auto importGroom = [&](const HairInstanceView& instance) -> const ImportedGroom&
		{
			for (const ImportedGroom& entry : imported)
			{
				if (entry.groom == instance.groom)
				{
					return entry;
				}
			}
			ImportedGroom entry{};
			entry.groom = instance.groom;
			if (instance.density.IsValid() && instance.densityBuilt)
			{
				entry.density = graph.ImportTexture(u8"HairGroomDensity", instance.density, _device.GetTextureDesc(instance.density), kGroomAccess, kGroomAccess);
			}
			entry.points = graph.ImportBuffer(u8"HairGroomPoints", instance.points, _device.GetBufferDesc(instance.points), kGroomAccess, kGroomAccess);
			entry.strands = graph.ImportBuffer(u8"HairGroomStrands", instance.strands, _device.GetBufferDesc(instance.strands), kGroomAccess, kGroomAccess);
			entry.clusters = graph.ImportBuffer(u8"HairGroomClusters", instance.clusters, _device.GetBufferDesc(instance.clusters), kGroomAccess, kGroomAccess);
			imported.push_back(entry);
			return imported.back();
		};
		imported.reserve(imported.size() + instances.size()); // importGroom が返す参照を保つ

		for (const HairInstanceView& instance : instances)
		{
			const ImportedGroom& groom{ importGroom(instance) };
			HairProjectInputs inputs{};
			inputs.points = groom.points;
			inputs.strands = groom.strands;
			inputs.clusters = groom.clusters;
			inputs.strandCount = instance.strandCount;
			inputs.pointCount = instance.pointCount;
			inputs.segmentCount = instance.segmentCount;
			inputs.maxRadius = instance.maxRadius;
			inputs.widthScale = instance.desc.widthScale;
			inputs.localToWorld = instance.desc.localToWorld;
			inputs.density = instance.densityBuilt ? groom.density : RGTextureHandle{};
			std::memcpy(inputs.boundsMin, instance.boundsMin, sizeof(inputs.boundsMin));
			std::memcpy(inputs.boundsMax, instance.boundsMax, sizeof(inputs.boundsMax));
			inputs.selfShadowOpacity = hairShadowProduct.shadow.valid ? hairShadowProduct.shadow.strandOpacity : 0.6f;
			// 本数 LOD: 画面上の大きさに比例して残す割合を下げる(StrandHair.md §7.1)。投影とラスタに同じ値を渡す。
			inputs.lodKeep = lodHeight > 0.0f ? std::clamp(HairInstanceProjectedDiameter(view, instance) / lodHeight, 1.0f / 128.0f, 1.0f) : 1.0f;
			rasterSettings.lodKeep = inputs.lodKeep;

			const RGBufferHandle segments{ _projectPass->AddPass(graph, view, inputs) };
			const RGBufferHandle colors{ _lightingPass->AddPass(graph, view, inputs, lighting, instance.desc.shading, instance.handle) };
			const HairMotion motion{ MakeHairMotion(view, instance.desc.localToWorld, instance.prevLocalToWorld) };

			// 太い毛(視点のすぐ近く)は不透明の四角形で先に描く。細い毛はその深度でテストされる。
			// どの毛もしきい値に届かないインスタンスでは積まない(線分 × 6 頂点を空回ししない)。
			rasterSettings.thickWidth = 0.0f;
			if (thickWidth > 0.0f && HairInstanceMaxProjectedWidth(view, instance) >= thickWidth)
			{
				rasterSettings.thickWidth = thickWidth;
				_thickPass->AddPass(graph, view, segments, instance.segmentCount, colors, sceneColor, sceneDepth, velocity, thickWidth, motion);
			}

			const HairRasterOutput raster{ _rasterPass->AddPass(graph, view, segments, instance.segmentCount, colors, sceneDepth, rasterSettings) };
			_compositePass->AddColor(graph, raster.color, sceneColor);
			_compositePass->AddDepth(graph, view, raster.depth, sceneDepth);
			if (velocity.IsValid())
			{
				_compositePass->AddVelocity(graph, view, raster.depth, velocity, motion);
			}
		}
		// SceneColor / SceneDepth は同じ実体へ描き込んだ(成果を発行し直さない)。
	}
}
