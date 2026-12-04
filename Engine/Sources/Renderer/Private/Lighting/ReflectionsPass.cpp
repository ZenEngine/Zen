#include "ReflectionsPass.h"
#include "../VisBuffer/MeshletCullPass.h" // CameraPositionFromWorldToView
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>

// パス定数(b2)の生成ミラー。
#include <Passes/Reflections.CsRtReflectionsTrace.g.h>

namespace zen
{
	namespace reflgen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogReflections, Info, All);

		static CVarFloat GCVarReflectionsMaxDistance(u8"r.Reflections.MaxDistance", 200.0f,
			u8"RT 反射のレイの長さ(m)。届かなければ空を映す");
		static CVarFloat GCVarReflectionsMaxRoughness(u8"r.Reflections.MaxRoughness", 0.6f,
			u8"RT 反射を試みる最大ラフネス(以遠はローカルプローブ / スカイの層に任せる)");

		// ヒット面のベースカラーを読む mip。反射像は resolve / テンポラルで均されるので、細かい mip は帯域の無駄になる
		// (1 画素の反射が覆うテクセル数は距離と粗さで変わるが、レイ微分は持たない)。
		constexpr float kHitAlbedoLod{ 2.0f };
	}

	ReflectionsPass::ReflectionsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _resolve{ device, shaders, psoCache }
	{
		// RayQuery を含む PSO は RT 対応デバイスでだけ作る(非対応機では作ろうとしない。モードは AddRtReflections が従来へ落とす)。
		if (device.SupportsRayTracing())
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.Reflections", "CsRtReflectionsTrace");
			desc.debugName = u8"RtReflectionsTracePipeline";
			_tracePipeline = psoCache.GetOrCreate(desc);
		}
	}

	bool ReflectionsPass::IsSupported() const noexcept
	{
		return _tracePipeline.IsValid();
	}

	float ReflectionsPass::MaxRoughness() noexcept
	{
		return std::clamp(GCVarReflectionsMaxRoughness.Get(), 0.0f, 1.0f);
	}

	RGTextureHandle ReflectionsPass::AddRtPasses(RenderGraph& graph, const RenderView& view, const SsrInputs& gbuffer,
		const uint32_t width, const uint32_t height, const ReflectionsTraceInputs& inputs, HistoryTexture& history)
	{
		// ローカルライトは合計 kMaxLocalLightsPerHit 件まで(点を先に取り、残りをスポットへ)。超過は黙って切らずに知らせる。
		const uint32_t pointCount{ (std::min)(inputs.pointLightCount, kMaxLocalLightsPerHit) };
		const uint32_t spotCount{ (std::min)(inputs.spotLightCount, kMaxLocalLightsPerHit - pointCount) };
		const bool lightsTruncated{ pointCount != inputs.pointLightCount || spotCount != inputs.spotLightCount };
		if (lightsTruncated && !_lightLimitLogged)
		{
			ZEN_LOG(LogReflections, Warning,
				u8"[Reflections] 反射に映る面を照らすライトが上限 {Limit} 件を超えています(点 {Points} + スポット {Spots})。"
				u8" 超えた分は反射の中で光りません(点 {UsedPoints} + スポット {UsedSpots} 件だけ評価)",
				kMaxLocalLightsPerHit, inputs.pointLightCount, inputs.spotLightCount, pointCount, spotCount);
		}
		_lightLimitLogged = lightsTruncated;

		// ヒットレコード 2 枚(SSR と同じ形式。交点の world は fp32 = resolve の重みの方向を遠景で丸めない)。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		colorDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle intersect{ graph.CreateTexture(u8"ReflectionsHitColor", colorDesc) };
		rhi::TextureDesc worldDesc{ colorDesc };
		worldDesc.format = rhi::TextureFormat::R32G32B32A32_Float;
		const RGTextureHandle hitWorld{ graph.CreateTexture(u8"ReflectionsHitWorld", worldDesc) };

		reflgen::gReflectionsCB base{};
		base.invViewProj = view.GetViewProj().InverseFast();
		base.cameraPos = CameraPositionFromWorldToView(view.GetWorldToView());
		base.frameIndex = static_cast<uint32_t>(view.GetFrameIndex() % 64);
		base.width = width;
		base.height = height;
		base.stochastic = 1u;
		base.maxRoughness = MaxRoughness();
		base.maxDistance = (std::max)(GCVarReflectionsMaxDistance.Get(), 0.1f);
		base.hitAlbedoLod = kHitAlbedoLod;
		base.tlasIndex = inputs.tlasSrv;
		base.shadeTableIndex = inputs.shadeTableSrv;
		base.shadeTableOffset = inputs.shadeTableOffset;
		base.skyCubeIndex = inputs.skyCubeSrv;
		base.pointLightBufferIndex = inputs.pointLightBufferSrv;
		base.pointLightCount = pointCount;
		base.spotLightBufferIndex = inputs.spotLightBufferSrv;
		base.spotLightCount = spotCount;
		base.sunDirection = inputs.sunDirection;
		base.sunIlluminance = inputs.sunIlluminance;
		const ProbeVolumeLightingParams& probe{ inputs.probeVolume };
		base.probePoolIndex = probe.poolSrv;
		base.indexGridIndex = probe.indexGridSrv;
		base.indexGridOffset = probe.indexGridOffset;
		base.brickMetaIndex = probe.brickMetaSrv;
		base.brickMetaOffset = probe.brickMetaOffset;
		base.gridOriginWs = probe.gridOrigin;
		base.cellSizeWs = probe.cellSize;
		base.gridCountX = probe.gridCount[0];
		base.gridCountY = probe.gridCount[1];
		base.gridCountZ = probe.gridCount[2];

		struct TracePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureUAV intersect{};
			RGTextureUAV hitWorld{};
		};
		const MaterialSystem* const materials{ inputs.materials };
		(void)graph.AddComputePass<TracePassData>(u8"RtReflectionsTrace",
			[&](ComputePassBuilder& builder, TracePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(gbuffer.depth));
				data.normal = builder.Read(graph.CreateSRV(gbuffer.normal));
				data.rm = builder.Read(graph.CreateSRV(gbuffer.roughnessMetallic));
				data.intersect = builder.Write(graph.CreateUAV(intersect));
				data.hitWorld = builder.Write(graph.CreateUAV(hitWorld));
				// マテリアルバッファは bindless 直読み: MaterialSystem::Flush の copy との順序を宣言する。
				// TLAS・シェーディングテーブル・ライト・プローブも bindless 直読み(同じグラフィックスキューの先行パスが書く)。
				if (materials != nullptr)
				{
					(void)DeclareMaterialBufferRead(builder, materials->GraphRef(graph));
				}
			},
			[device = &_device, pipeline = _tracePipeline, base, materials, width, height](
				const RenderGraphRegistry& registry, const TracePassData& data, rhi::CommandContext& ctx)
			{
				reflgen::gReflectionsCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.intersectUav = registry.GetUavIndex(data.intersect);
				constants.hitWorldUav = registry.GetUavIndex(data.hitWorld);
				// マテリアルバッファの SRV は record 時に引く(再生成で index が変わっても最新)。
				constants.materialParamsIndex = materials != nullptr ? materials->BufferSrvIndex() : rhi::InvalidBindlessIndex;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		return _resolve.AddResolveAndTemporal(graph, view, gbuffer, intersect, hitWorld, width, height, history, base.maxRoughness);
	}
}
