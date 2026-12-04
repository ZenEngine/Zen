#include "VisBufferResolvePass.h"
#include <ZnRenderer/PsoCache.h>
#include "MeshletCullPass.h"
#include "MeshletScene.h"
#include "VisBufferPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include "../Pipeline/PipelineCommon.h" // SpecularAaStrength()(ラスタ経路と同じ値を使う)
#include <ZnCore/Console/Console.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <iterator>
#include <Passes/VisBufferResolve.CsVisBufferResolveDefault.g.h>
#include <Passes/VisBufferResolveBin.CsResolveBinCount.g.h>
#include <algorithm>
#include <cstring>

namespace zen
{
	namespace
	{
		using VisBufferResolveConstants = generated::targets::windows_dx12::VisBufferResolveConstantsCB;
		using VisBufferResolveBinConstants = generated::targets::windows_dx12::gBinCB;

		// 既定 Off: async にするかは AsyncComputeBenchmark(交互測定)で当該 GPU/シーンの差を見てから決める
		// (SSAO/Bloom の async は 3ms 級フレームでキュー跨ぎの固定費が勝って悪化した)。
		// 既定 On(2026-10-05): AsyncComputeBenchmark.VisBufferResolveAsyncOnOffInterleaved(Sponza 1080p・交互・中央値 n=96)を
		// 3 回とも async1 が速い(−0.97 / −0.81 / −0.93 ms)。
		CVarInt GCVarVisBufferResolveAsync(u8"r.VisBuffer.ResolveAsync", 1,
			u8"VisBuffer のコンピュートリゾルブ(分類 + バケット毎 DispatchIndirect)を async compute キューで回す: "
			u8"0=Off(グラフィックスキュー) 1=On(シャドウのラスタと重なる。シャドウの meshlet カリングはグラフィックスへ戻す)");

		// 切り分け用(既定 0。MeshletCookQuality.md §84.1): G-Buffer の法線を法線マップの前の頂点法線にする。法線ビュー(viewmode 3)で
		// 「法線マップ込み」と「無し」の画を撮り分けるため。VisBuffer のリゾルブだけ(レガシーのラスタ経路は変えない)。ライティングにも効く。
		CVarInt GCVarDebugGBufferVertexNormal(u8"r.Debug.GBufferVertexNormal", 0,
			u8"切り分け用: G-Buffer の法線を法線マップを当てる前の法線にする(VisBuffer のリゾルブだけ): 0=Off(既定) 1=頂点法線の補間 2=三角形の面法線(MeshletCookQuality.md §116.18)");

		constexpr uint32_t kTileSizePixels{ 128 };  // VisBufferResolveBin.slang の kTileSizePixels
		constexpr uint32_t kQuadsPerGroup{ 16 };    // VisBufferResolve.slang の kVisBufferResolveQuadsPerGroup
		constexpr uint32_t kMaxBuckets{ 0xFFFFu };  // quad エントリのバケット欄(16bit)と ScanTiles の Dispatch 上限

		[[nodiscard]] rhi::BufferDesc MakeResolveBinBufferDesc(const uint64_t sizeInBytes, const rhi::BufferUsage usage)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = (std::max)(sizeInBytes, uint64_t{ 16 });
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
	}

	bool VisBufferResolveAsyncEnabled()
	{
		return GCVarVisBufferResolveAsync.Get() != 0;
	}

	VisBufferResolvePass::VisBufferResolvePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// リゾルブの PSO はマテリアル由来(MaterialShaderCache の VisBufferResolve 経路 = コンピュート PSO。既定マテリアル含む)
		// で、MeshletScene::ResolveBuckets() がフレームごとのユニーク集合を供給する。ここで持つのは分類(バケット非依存)だけ。
		const auto make = [&](const char* entry, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.VisBufferResolveBin", entry);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = make("CsResolveBinClear", u8"VisBufferResolveBinClear");
		_captureDepthPipeline = make("CsResolveBinCaptureDepth", u8"VisBufferResolveBinCaptureDepth");
		_markLegacyPipeline = make("CsResolveBinMarkLegacy", u8"VisBufferResolveBinMarkLegacy");
		_countPipeline = make("CsResolveBinCount", u8"VisBufferResolveBinCount");
		_scanTilesPipeline = make("CsResolveBinScanTiles", u8"VisBufferResolveBinScanTiles");
		_scanBucketsPipeline = make("CsResolveBinScanBuckets", u8"VisBufferResolveBinScanBuckets");
		_scatterPipeline = make("CsResolveBinScatter", u8"VisBufferResolveBinScatter");
	}

	VisBufferResolvePass::~VisBufferResolvePass()
	{
	}

	GBufferOutput VisBufferResolvePass::CreateTargets(RenderGraph& graph, const uint32_t width, const uint32_t height,
		const VisBufferOutput& visBuffer, const bool clear) const
	{
		const auto makeTargetDesc = [&](const rhi::TextureFormat format)
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			// RT = レガシー描画(非メッシュレット)が同じターゲットへラスタする / UAV = コンピュートリゾルブが書く。
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource
				| rhi::TextureUsage::UnorderedAccess;
			return desc;
		};
		GBufferOutput output{};
		output.depth = visBuffer.depth; // 深度は VisBuffer ラスタが確定済み(reverse-Z 共有契約)
		rhi::TextureDesc baseColorDesc{ makeTargetDesc(kGBufferBaseColorFormat) };
		baseColorDesc.srgb = kGBufferBaseColorSrgb; // RTV / SRV は sRGB・UAV は線形のビュー(コンピュートのリゾルブが符号化して書く)
		output.baseColor = graph.CreateTexture(u8"VisBufferGBufferBaseColor", baseColorDesc);
		output.normal = graph.CreateTexture(u8"VisBufferGBufferNormal", makeTargetDesc(kGBufferNormalFormat));
		output.rm = graph.CreateTexture(u8"VisBufferGBufferRm", makeTargetDesc(kGBufferRoughnessMetallicFormat));
		rhi::TextureDesc emissiveDesc{ makeTargetDesc(kGBufferEmissiveFormat) };
		std::copy(std::begin(kGBufferEmissiveClearColor), std::end(kGBufferEmissiveClearColor), emissiveDesc.clearColor);
		output.emissive = graph.CreateTexture(u8"VisBufferGBufferEmissive", emissiveDesc); // G-Buffer3(GBufferEmissiveAoUnlit.md)
		if (clear)
		{
			// 背景(リゾルブが書かない画素)= 0。draw の無いラスタパスのクリアだけ(圧縮クリア = ほぼ無料)。
			struct ClearPassData
			{
				uint32_t unused{ 0 };
			};
			graph.AddRasterPass<ClearPassData>(u8"VisBufferGBufferClear",
				[&](RasterPassBuilder& builder, ClearPassData&)
				{
					builder.UseColorTarget(graph.CreateRTV(output.baseColor), rhi::RenderTargetAction::Clear_Store);
					builder.UseColorTarget(graph.CreateRTV(output.normal), rhi::RenderTargetAction::Clear_Store);
					builder.UseColorTarget(graph.CreateRTV(output.rm), rhi::RenderTargetAction::Clear_Store);
					builder.UseColorTarget(graph.CreateRTV(output.emissive), rhi::RenderTargetAction::Clear_Store, GBufferEmissiveClearLinearColor());
				},
				[](const RenderGraphRegistry&, const ClearPassData&, rhi::CommandContext&) {});
		}
		return output;
	}

	RGTextureHandle VisBufferResolvePass::AddCaptureDepthPass(RenderGraph& graph, const uint32_t width,
		const uint32_t height, const RGTextureHandle depth) const
	{
		rhi::TextureDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = rhi::TextureFormat::R32_Float;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle captured{ graph.CreateTexture(u8"VisBufferPreLegacyDepth", desc) };
		struct CapturePassData
		{
			RGTextureSRV depth{};
			RGTextureUAV captured{};
		};
		graph.AddComputePass<CapturePassData>(u8"VisBufferResolveCaptureDepth",
			[&](ComputePassBuilder& builder, CapturePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(depth));
				data.captured = builder.Write(graph.CreateUAV(captured));
			},
			[device = &_device, pipeline = _captureDepthPipeline, width, height](
				const RenderGraphRegistry& registry, const CapturePassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveBinConstants constants{};
				constants.width = width;
				constants.height = height;
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.legacyMaskUav = registry.GetUavIndex(data.captured);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return captured;
	}

	RGTextureHandle VisBufferResolvePass::AddLegacyMaskPass(RenderGraph& graph, const uint32_t width,
		const uint32_t height, const RGTextureHandle depth, const RGTextureHandle captured,
		const RGTextureHandle phase2Payload) const
	{
		struct MarkPassData
		{
			RGTextureSRV depth{};
			RGTextureSRV phase2Payload{};
			RGTextureUAV mask{};
		};
		graph.AddComputePass<MarkPassData>(u8"VisBufferResolveMarkLegacy",
			[&](ComputePassBuilder& builder, MarkPassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(depth));
				if (phase2Payload.IsValid())
				{
					data.phase2Payload = builder.Read(graph.CreateSRV(phase2Payload));
				}
				data.mask = builder.ReadWrite(graph.CreateUAV(captured)); // 写した深度を読んで同じ画素へマスクを書く
			},
			[device = &_device, pipeline = _markLegacyPipeline, width, height](
				const RenderGraphRegistry& registry, const MarkPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveBinConstants constants{};
				constants.width = width;
				constants.height = height;
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.phase2PayloadSrv = data.phase2Payload.IsValid() ? registry.GetSrvIndex(data.phase2Payload) : 0xFFFFFFFFu;
				constants.legacyMaskUav = registry.GetUavIndex(data.mask);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return captured;
	}

	GBufferOutput VisBufferResolvePass::AddPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
		const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
		const float timeSeconds, const VisBufferResolveExposure& exposure)
	{
		const GBufferOutput output{ CreateTargets(graph, width, height, visBuffer) };
		AddResolvePasses(graph, width, height, scene, cull, visBuffer, viewProj, cameraPos, materials, timeSeconds,
			output, RGTextureHandle{}, {}, exposure);
		return output;
	}

	void VisBufferResolvePass::AddResolvePasses(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
		const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
		const float timeSeconds, const GBufferOutput& target, const RGTextureHandle legacyMask, const Span<const RGTextureHandle> extraReads,
		const VisBufferResolveExposure& exposure)
	{
		const Span<const rhi::PipelineHandle> buckets{ scene.ResolveBuckets() };
		// バケット数は quad エントリの 16bit 欄に収まる前提(実運用は数十〜数百)。超過分は分類 CS が対象外にする。
		const uint32_t bucketCount{ static_cast<uint32_t>((std::min)(buckets.size(), size_t{ kMaxBuckets })) };
		ZEN_ASSERT(buckets.size() <= kMaxBuckets);
		const uint32_t quadsX{ (width + 1) / 2 };
		const uint32_t quadsY{ (height + 1) / 2 };
		const uint32_t tilesX{ (width + kTileSizePixels - 1) / kTileSizePixels };
		const uint32_t tilesY{ (height + kTileSizePixels - 1) / kTileSizePixels };
		const uint32_t tileCount{ tilesX * tilesY };
		const uint64_t quadCount{ static_cast<uint64_t>(quadsX) * quadsY };

		// ---- 分類の作業バッファ(フレーム一時)。quad リストは最悪「全 quad × 4 バケット」ぶん確保する
		//      (1 画素は 1 バケットにしか属さないので quad あたりのエントリは画素数 = 4 以下)。 ----
		constexpr rhi::BufferUsage kResolveBinUavSrv{ rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource };
		const uint64_t bucketTileBytes{ static_cast<uint64_t>(bucketCount) * tileCount * 4 };
		const RGBufferHandle counts{ graph.CreateBuffer(u8"VisBufferResolveBinCounts", MakeResolveBinBufferDesc(bucketTileBytes, kResolveBinUavSrv)) };
		const RGBufferHandle tileOffsets{ graph.CreateBuffer(u8"VisBufferResolveBinTileOffsets", MakeResolveBinBufferDesc(bucketTileBytes, kResolveBinUavSrv)) };
		const RGBufferHandle bucketInfo{ graph.CreateBuffer(u8"VisBufferResolveBucketInfo",
			MakeResolveBinBufferDesc(static_cast<uint64_t>(bucketCount) * 8, kResolveBinUavSrv)) };
		const RGBufferHandle dispatchArgs{ graph.CreateBuffer(u8"VisBufferResolveDispatchArgs",
			MakeResolveBinBufferDesc(static_cast<uint64_t>(bucketCount) * 12, kResolveBinUavSrv | rhi::BufferUsage::Indirect)) };
		const RGBufferHandle quadEntries{ graph.CreateBuffer(u8"VisBufferResolveQuadEntries", MakeResolveBinBufferDesc(quadCount * 16, kResolveBinUavSrv)) };
		const RGBufferHandle quadList{ graph.CreateBuffer(u8"VisBufferResolveQuadList", MakeResolveBinBufferDesc(quadCount * 16, kResolveBinUavSrv)) };

		VisBufferResolveBinConstants bin{};
		bin.instancesSrv = scene.InstancesSrv();
		bin.meshesSrv = scene.MeshesSrv();
		bin.slotsSrv = scene.SlotsSrv();
		bin.width = width;
		bin.height = height;
		bin.quadsX = quadsX;
		bin.quadsY = quadsY;
		bin.tilesX = tilesX;
		bin.tileCount = tileCount;
		bin.bucketCount = bucketCount;
		bin.legacyMaskSrv = 0xFFFFFFFFu;
		bin.phase2PayloadSrv = 0xFFFFFFFFu;

		// ---- 1. カウンタのクリア ----
		struct ClearPassData
		{
			RGBufferWriteAccess counts{};
		};
		if (bucketCount > 0)
		{
			graph.AddComputePass<ClearPassData>(u8"VisBufferResolveBinClear",
				[&](ComputePassBuilder& builder, ClearPassData& data)
				{
					data.counts = builder.Write(counts, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _clearPipeline, bin](
					const RenderGraphRegistry& registry, const ClearPassData& data, rhi::CommandContext& ctx)
				{
					VisBufferResolveBinConstants constants{ bin };
					constants.countsUav = registry.GetUavIndex(data.counts);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((bin.bucketCount * bin.tileCount + 63) / 64, 1, 1);
				});
		}

		// ---- 2. 画素 → (バケット, カバレッジ) の quad エントリと (バケット, タイル) 内の順位。背景の 0 埋め ----
		struct CountPassData
		{
			RGTextureSRV visBuffer{};
			RGBufferReadAccess visibleList{};
			RGTextureSRV legacyMask{};
			RGBufferWriteAccess counts{};
			RGBufferWriteAccess quadEntries{};
		};
		graph.AddComputePass<CountPassData>(u8"VisBufferResolveBinCount",
			[&](ComputePassBuilder& builder, CountPassData& data)
			{
				data.visBuffer = builder.Read(graph.CreateSRV(visBuffer.visBuffer));
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				if (legacyMask.IsValid())
				{
					data.legacyMask = builder.Read(graph.CreateSRV(legacyMask));
				}
				if (bucketCount > 0)
				{
					data.counts = builder.ReadWrite(counts, rhi::PipelineAccess::UavCompute);
				}
				data.quadEntries = builder.Write(quadEntries, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _countPipeline, bin](
				const RenderGraphRegistry& registry, const CountPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveBinConstants constants{ bin };
				constants.visBufferSrv = registry.GetSrvIndex(data.visBuffer);
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				if (data.legacyMask.IsValid())
				{
					constants.legacyMaskSrv = registry.GetSrvIndex(data.legacyMask);
				}
				constants.countsUav = data.counts.IsValid() ? registry.GetUavIndex(data.counts) : 0u;
				constants.quadEntriesUav = registry.GetUavIndex(data.quadEntries);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((bin.quadsX + 7) / 8, (bin.quadsY + 7) / 8, 1);
			});
		if (bucketCount == 0)
		{
			return; // バケット無し(書く画素が無い)
		}

		// ---- 3. タイル方向の排他プレフィックス(1 グループ = 1 バケット)----
		struct ScanTilesPassData
		{
			RGBufferReadAccess counts{};
			RGBufferWriteAccess tileOffsets{};
			RGBufferWriteAccess bucketInfo{};
		};
		graph.AddComputePass<ScanTilesPassData>(u8"VisBufferResolveBinScanTiles",
			[&](ComputePassBuilder& builder, ScanTilesPassData& data)
			{
				data.counts = builder.Read(counts, rhi::PipelineAccess::SrvCompute);
				data.tileOffsets = builder.Write(tileOffsets, rhi::PipelineAccess::UavCompute);
				data.bucketInfo = builder.Write(bucketInfo, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _scanTilesPipeline, bin](
				const RenderGraphRegistry& registry, const ScanTilesPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveBinConstants constants{ bin };
				constants.countsSrv = registry.GetSrvIndex(data.counts);
				constants.tileOffsetsUav = registry.GetUavIndex(data.tileOffsets);
				constants.bucketInfoUav = registry.GetUavIndex(data.bucketInfo);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(bin.bucketCount, 1, 1);
			});

		// ---- 4. バケット方向の排他プレフィックス → {先頭, quad 数} と DispatchIndirect 引数 ----
		struct ScanBucketsPassData
		{
			RGBufferWriteAccess bucketInfo{};
			RGBufferWriteAccess dispatchArgs{};
		};
		graph.AddComputePass<ScanBucketsPassData>(u8"VisBufferResolveBinScanBuckets",
			[&](ComputePassBuilder& builder, ScanBucketsPassData& data)
			{
				data.bucketInfo = builder.ReadWrite(bucketInfo, rhi::PipelineAccess::UavCompute);
				data.dispatchArgs = builder.Write(dispatchArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _scanBucketsPipeline, bin](
				const RenderGraphRegistry& registry, const ScanBucketsPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveBinConstants constants{ bin };
				constants.bucketInfoUav = registry.GetUavIndex(data.bucketInfo);
				constants.dispatchArgsUav = registry.GetUavIndex(data.dispatchArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		// ---- 5. quad コマンドを「バケット先頭 + タイル先頭 + 順位」へ散布 ----
		struct ScatterPassData
		{
			RGBufferReadAccess quadEntries{};
			RGBufferReadAccess tileOffsets{};
			RGBufferReadAccess bucketInfo{};
			RGBufferWriteAccess quadList{};
		};
		graph.AddComputePass<ScatterPassData>(u8"VisBufferResolveBinScatter",
			[&](ComputePassBuilder& builder, ScatterPassData& data)
			{
				data.quadEntries = builder.Read(quadEntries, rhi::PipelineAccess::SrvCompute);
				data.tileOffsets = builder.Read(tileOffsets, rhi::PipelineAccess::SrvCompute);
				data.bucketInfo = builder.Read(bucketInfo, rhi::PipelineAccess::SrvCompute);
				data.quadList = builder.Write(quadList, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _scatterPipeline, bin](
				const RenderGraphRegistry& registry, const ScatterPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveBinConstants constants{ bin };
				constants.quadEntriesSrv = registry.GetSrvIndex(data.quadEntries);
				constants.tileOffsetsSrv = registry.GetSrvIndex(data.tileOffsets);
				constants.bucketInfoSrv = registry.GetSrvIndex(data.bucketInfo);
				constants.quadListUav = registry.GetUavIndex(data.quadList);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((bin.quadsX + 7) / 8, (bin.quadsY + 7) / 8, 1);
			});

		// ---- 6. バケット(= リゾルブシェーダ)ごとに 1 回の DispatchIndirect ----
		// バケット(ユニーク resolve PSO)は Execute ラムダのキャプチャ 2048B 制限があるため、
		// ハンドル配列は graph のフレームメモリへコピーして span で運ぶ。
		const Span<rhi::PipelineHandle> bucketCopy{ graph.AllocateFrameArray<rhi::PipelineHandle>(bucketCount) };
		std::memcpy(bucketCopy.data(), buckets.data(), bucketCount * sizeof(rhi::PipelineHandle));
		const Span<uint8_t> twoSidedCopy{ graph.AllocateFrameArray<uint8_t>(bucketCount) };
		for (uint32_t bucket = 0; bucket < bucketCount; ++bucket)
		{
			twoSidedCopy[bucket] = scene.IsTwoSidedBucket(bucket) ? uint8_t{ 1 } : uint8_t{ 0 };
		}
		struct ResolvePassData
		{
			RGTextureSRV visBuffer{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess quadList{};
			RGBufferReadAccess bucketInfo{};
			RGBufferReadAccess dispatchArgs{};
			RGTextureUAV baseColor{};
			RGTextureUAV normal{};
			RGTextureUAV rm{};
			RGTextureUAV emissive{};
		};
		const uint32_t materialBufferSrv{ materials.srvIndex };
		graph.AddComputePass<ResolvePassData>(u8"VisBufferResolve",
			[&](ComputePassBuilder& builder, ResolvePassData& data)
			{
				data.visBuffer = builder.Read(graph.CreateSRV(visBuffer.visBuffer));
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				data.quadList = builder.Read(quadList, rhi::PipelineAccess::SrvCompute);
				data.bucketInfo = builder.Read(bucketInfo, rhi::PipelineAccess::SrvCompute);
				data.dispatchArgs = builder.Read(dispatchArgs, rhi::PipelineAccess::IndirectArgs);
				// マテリアル評価が bindless で直読みする、このグラフ内で書かれた永続テクスチャ(地形の合成地表)。
				// 読みの宣言 = 書き手(グラフィックスキューの合成 CS)との依存辺 + SRV レイアウトへの遷移。index は使わない。
				for (const RGTextureHandle extra : extraReads)
				{
					(void)builder.Read(graph.CreateSRV(extra), rhi::PipelineAccess::SrvCompute);
				}
				// 画素ごとに 1 回だけ書く(バケット間で重ならない)= dispatch 間の UAV バリアは不要。
				// 旧内容に依存(クリア値の背景・レガシー描画の画素は書かない)= ReadWrite で生産者を保持する。
				data.baseColor = builder.ReadWrite(graph.CreateUAV(target.baseColor));
				data.normal = builder.ReadWrite(graph.CreateUAV(target.normal));
				data.rm = builder.ReadWrite(graph.CreateUAV(target.rm));
				data.emissive = builder.ReadWrite(graph.CreateUAV(target.emissive));
				// resolve CS が共有マテリアルバッファを直読み: MaterialSystem::Flush の copy との順序を宣言する。
				(void)DeclareMaterialBufferRead(builder, materials);
			},
			[device = &_device, buckets = Span<const rhi::PipelineHandle>{ bucketCopy.data(), bucketCopy.size() },
				width, height, viewProj, cameraPos,
				instancesSrv = scene.InstancesSrv(), meshesSrv = scene.MeshesSrv(),
				exposureStateSrvPlusOne = exposure.stateSrvPlusOne, manualExposure = exposure.manual, slotsSrv = scene.SlotsSrv(), materialBufferSrv, timeSeconds,
				debugVertexNormal = static_cast<uint32_t>(std::clamp(GCVarDebugGBufferVertexNormal.Get(), 0, 2)),
				twoSided = Span<const uint8_t>{ twoSidedCopy.data(), twoSidedCopy.size() }, windSrv = scene.FoliageWindSrv(),
				impostorViews = scene.ImpostorViewsPerAxis()](
				const RenderGraphRegistry& registry, const ResolvePassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveConstants constants{};
				constants.gResolveViewProj = viewProj;
				constants.gResolveCameraPos = cameraPos;
				constants.gResolveTime = timeSeconds;
				constants.gVisBufferSrv = registry.GetSrvIndex(data.visBuffer);
				constants.gVisibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.gResolveInstancesSrv = instancesSrv;
				constants.gResolveMeshesSrv = meshesSrv;
				constants.gResolveExposureStateSrvPlusOne = exposureStateSrvPlusOne;
				constants.gResolveManualExposure = manualExposure;
				constants.gResolveDebugVertexNormal = debugVertexNormal;
				constants.gSlotsSrv = slotsSrv;
				constants.gMaterialBufferSrv = materialBufferSrv;
				constants.gOutputWidth = width;
				constants.gOutputHeight = height;
				constants.gResolveQuadListSrv = registry.GetSrvIndex(data.quadList);
				constants.gResolveBucketInfoSrv = registry.GetSrvIndex(data.bucketInfo);
				constants.gGBufferBaseColorUav = registry.GetUavIndex(data.baseColor);
				constants.gGBufferNormalUav = registry.GetUavIndex(data.normal);
				constants.gGBufferRmUav = registry.GetUavIndex(data.rm);
				constants.gGBufferEmissiveUav = registry.GetUavIndex(data.emissive);
				constants.gResolveWindSrv = windSrv; // 植生の風(ラスタと同じ変位で位置を復元)
				constants.gResolveImpostorViewsPerAxis = impostorViews;
				constants.gResolveSpecularAaStrength = SpecularAaStrength(); // ラスタ経路と同値(§見た目一致)
				const rhi::BufferHandle args{ registry.GetBuffer(data.dispatchArgs) };
				for (uint32_t bucket = 0; bucket < buckets.size(); ++bucket)
				{
					if (!buckets[bucket].IsValid())
					{
						continue; // 死にバケット(参照 0。quad 数も 0)
					}
					constants.gResolveBucketIndex = bucket;
					// TwoSided バケット(Foliage.md M1): 裏面画素で法線を視線側へ反転する(判定は面法線 vs 視線)。
					constants.gResolveTwoSided = twoSided[bucket] != 0 ? 1u : 0u;
					ctx.SetPipeline(buckets[bucket]);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(args, static_cast<uint64_t>(bucket) * 12);
				}
			});
	}
}
