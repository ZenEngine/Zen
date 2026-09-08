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
#include <ZnRhi/Rhi.h>
#include <Passes/VisBufferResolve.PsVisBufferResolveDefault.g.h>

namespace zen
{
	namespace
	{
		using VisBufferResolveConstants = generated::targets::windows_dx12::VisBufferResolveConstantsCB;
	}

	VisBufferResolvePass::VisBufferResolvePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// リゾルブの PSO はマテリアル由来(MaterialShaderCache の VisBufferResolve 経路。既定マテリアル含む)
		// で、MeshletScene::ResolveBuckets() がフレームごとのユニーク集合を供給する。ここで持つのは
		// タイル分類 CS(バケット非依存)だけ。
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.VisBufferResolve", "CsVisBufferClassify");
		desc.debugName = u8"VisBufferClassify";
		_classifyPipeline = psoCache.GetOrCreate(desc);
	}

	VisBufferResolvePass::~VisBufferResolvePass()
	{
	}

	GBufferOutput VisBufferResolvePass::AddPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
		const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
		const float timeSeconds)
	{
		return AddPassInternal(graph, width, height, scene, cull, visBuffer, viewProj, cameraPos,
			materials, timeSeconds, nullptr);
	}

	void VisBufferResolvePass::AddAppendPass(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
		const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
		const float timeSeconds, const GBufferOutput& target)
	{
		(void)AddPassInternal(graph, width, height, scene, cull, visBuffer, viewProj, cameraPos,
			materials, timeSeconds, &target);
	}

	GBufferOutput VisBufferResolvePass::AddPassInternal(
		RenderGraph& graph, const uint32_t width, const uint32_t height,
		const MeshletScene& scene, const MeshletCullOutputs& cull, const VisBufferOutput& visBuffer,
		const Matrix44f& viewProj, const Vector3f& cameraPos, const MaterialBufferRef& materials,
		const float timeSeconds, const GBufferOutput* appendTarget)
	{
		GBufferOutput output{};
		const uint32_t materialBufferSrv{ materials.srvIndex };
		if (appendTarget != nullptr)
		{
			// 追記(相2)モード: 既存 MRT へ Load_Store。payload はクリア済み前提(勝ち画素だけ残る)。
			output = *appendTarget;
		}
		else
		{
			output.depth = visBuffer.depth; // 深度は VisBuffer ラスタが確定済み(reverse-Z 共有契約)

			const auto makeTargetDesc = [&](rhi::TextureFormat format)
			{
				rhi::TextureDesc desc{};
				desc.width = width;
				desc.height = height;
				desc.format = format;
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				return desc;
			};
			output.baseColor = graph.CreateTexture(u8"VisBufferGBufferBaseColor", makeTargetDesc(kGBufferBaseColorFormat));
			output.normal = graph.CreateTexture(u8"VisBufferGBufferNormal", makeTargetDesc(kGBufferNormalFormat));
			output.rm = graph.CreateTexture(u8"VisBufferGBufferRm", makeTargetDesc(kGBufferRoughnessMetallicFormat));
		}

		// タイル分類マスク(uint × タイル数。bit b = バケット b がタイル内に存在)。8x8px タイル。
		constexpr uint32_t kTileSize{ 8 };
		const uint32_t tilesX{ (width + kTileSize - 1) / kTileSize };
		const uint32_t tilesY{ (height + kTileSize - 1) / kTileSize };
		rhi::BufferDesc maskDesc{};
		maskDesc.sizeInBytes = static_cast<uint64_t>(tilesX) * tilesY * 4;
		maskDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess;
		maskDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle tileMask{ graph.CreateBuffer(u8"VisBufferResolveTileMask", maskDesc) };

		// ---- 分類 CS: 1 グループ = 1 タイル。全画素の payload → バケットをビットマスクへ集約。 ----
		struct ClassifyPassData
		{
			RGTextureSRV visBuffer{};
			RGBufferReadAccess visibleList{};
			RGBufferWriteAccess tileMask{};
		};
		graph.AddComputePass<ClassifyPassData>(u8"VisBufferClassify",
			[&](ComputePassBuilder& builder, ClassifyPassData& data)
			{
				data.visBuffer = builder.Read(graph.CreateSRV(visBuffer.visBuffer), rhi::PipelineAccess::SrvCompute);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				data.tileMask = builder.Write(tileMask, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _classifyPipeline, width, height, tilesX, tilesY,
				instancesSrv = scene.InstancesSrv(), slotsSrv = scene.SlotsSrv()](
				const RenderGraphRegistry& registry, const ClassifyPassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveConstants constants{};
				constants.gVisBufferSrv = registry.GetSrvIndex(data.visBuffer);
				constants.gVisibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.gResolveInstancesSrv = instancesSrv;
				constants.gSlotsSrv = slotsSrv;
				constants.gOutputWidth = width;
				constants.gOutputHeight = height;
				constants.gTileMaskIndex = registry.GetUavIndex(data.tileMask);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(tilesX, tilesY, 1); // 8K でも 1024×540 グループ = 65535 上限内
			});

		struct ResolvePassData
		{
			RGTextureSRV visBuffer{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess tileMask{};
		};
		// バケット(ユニーク resolve PSO)は少数前提。Execute ラムダのキャプチャは 2048B 制限があるため、
		// ハンドル配列は graph のフレームメモリへコピーして span で運ぶ。
		const Span<const rhi::PipelineHandle> buckets{ scene.ResolveBuckets() };
		const Span<rhi::PipelineHandle> bucketCopy{ graph.AllocateFrameArray<rhi::PipelineHandle>(buckets.size()) };
		std::memcpy(bucketCopy.data(), buckets.data(), buckets.size() * sizeof(rhi::PipelineHandle));

		const rhi::RenderTargetAction targetAction{ appendTarget != nullptr
			? rhi::RenderTargetAction::Load_Store : rhi::RenderTargetAction::Clear_Store };
		graph.AddRasterPass<ResolvePassData>(appendTarget != nullptr ? u8"VisBufferResolveAppend" : u8"VisBufferResolve",
			[&](RasterPassBuilder& builder, ResolvePassData& data)
			{
				builder.UseColorTarget(graph.CreateRTV(output.baseColor), targetAction);
				builder.UseColorTarget(graph.CreateRTV(output.normal), targetAction);
				builder.UseColorTarget(graph.CreateRTV(output.rm), targetAction);
				data.visBuffer = builder.Read(graph.CreateSRV(visBuffer.visBuffer), rhi::PipelineAccess::SrvPixel);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvPixel);
				data.tileMask = builder.Read(tileMask, rhi::PipelineAccess::SrvNonPixel); // VS が読む
				// resolve PS が共有マテリアルバッファを直読み: MaterialSystem::Flush の copy との順序を宣言する。
				(void)DeclareMaterialBufferRead(builder, materials);
			},
			[device = &_device, buckets = Span<const rhi::PipelineHandle>{ bucketCopy.data(), bucketCopy.size() },
				width, height, viewProj, cameraPos, tilesX, tilesY,
				instancesSrv = scene.InstancesSrv(), slotsSrv = scene.SlotsSrv(), materialBufferSrv, timeSeconds,
				twoSidedBucketMask = scene.TwoSidedBucketMask(), windSrv = scene.FoliageWindSrv(), impostorViews = scene.ImpostorViewsPerAxis()](
				const RenderGraphRegistry& registry, const ResolvePassData& data, rhi::CommandContext& ctx)
			{
				VisBufferResolveConstants constants{};
				constants.gResolveViewProj = viewProj;
				constants.gResolveCameraPos = cameraPos;
				constants.gResolveTime = timeSeconds;
				constants.gVisBufferSrv = registry.GetSrvIndex(data.visBuffer);
				constants.gVisibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.gResolveInstancesSrv = instancesSrv;
				constants.gSlotsSrv = slotsSrv;
				constants.gMaterialBufferSrv = materialBufferSrv;
				constants.gOutputWidth = width;
				constants.gOutputHeight = height;
				constants.gTileMaskIndex = registry.GetSrvIndex(data.tileMask);
				constants.gResolveWindSrv = windSrv; // 植生の風(ラスタと同じ変位で位置を復元)
				constants.gResolveImpostorViewsPerAxis = impostorViews;
				constants.gResolveSpecularAaStrength = SpecularAaStrength(); // ラスタ経路と同値(§見た目一致)
				// バケットごとに**タイルクアッドの DrawInstanced**(1 インスタンス = 8x8px タイル)。
				// VS がマスクを読み、自バケットの画素が無いタイルを NaN で棄却 = PS はバケットが存在する
				// タイルでしか走らない。タイル内の混在は PS のバケット早期棄却(最小ロード discard)が解決。
				const uint32_t tileCount{ tilesX * tilesY };
				for (uint32_t bucket = 0; bucket < buckets.size(); ++bucket)
				{
					if (!buckets[bucket].IsValid())
					{
						continue;
					}
					constants.gResolveBucketIndex = bucket;
					// TwoSided バケット(Foliage.md M1): 裏面画素で法線を視線側へ反転する(PS 側の判定は面法線 vs 視線)。
					constants.gResolveTwoSided = (bucket < 32 && ((twoSidedBucketMask >> bucket) & 1u) != 0) ? 1u : 0u;
					ctx.SetPipeline(buckets[bucket]);
					UploadPassConstants(*device, ctx, constants);
					ctx.Draw(6, tileCount, 0, 0); // 6 頂点 = タイルクアッド(2 三角形)× タイル数
				}
			});

		return output;
	}
}
