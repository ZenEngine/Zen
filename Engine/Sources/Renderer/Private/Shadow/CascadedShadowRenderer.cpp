#include "CascadedShadowRenderer.h"
#include <ZnRenderer/PsoCache.h>
#include "MeshletShadowPass.h"
#include "../VisBuffer/MeshletStats.h"
#include "ShadowCascadeFit.h"
#include "ShadowCache.h"
#include "ShadowDrawSupport.h"
#include "../Common/HzbPass.h"
#include "../VisBuffer/MeshletCullPass.h"
#include "../VisBuffer/MeshletScene.h"
#include "../Common/SpdPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/RendererDrawListTags.h>        // ShadowReceiverPacketKind
#include <ZnRenderer/Pipeline/SceneTextures.h>      // kGBufferDepthFormat(受光面の印の深度テスト)
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <cmath>
#include <cstring>
#include <optional>

// SDSM 深度リダクションのパス定数ミラー。
#include <Passes/DepthReduce.CsDepthReduce.g.h>
// 真 SDSM(GPU カスケードフィット)のパス定数ミラー。
#include <Passes/ShadowCascadeFit.CsShadowCascadeFit.g.h>
// 受光面再投影 HZB(r.Shadow.Meshlet.Occlusion 2)のパス定数ミラー。
#include <Passes/ShadowReceiverHzb.CsReceiverScatter.g.h>
#include <bit>

namespace zen
{
	namespace shadowgen = generated::targets::windows_dx12;

	namespace
	{
		// カスケードごとの深度パスの名前(GPU 時間をカスケード別に見るため。rendergraph.dump / stats.GPU)。
		constexpr const char8_t* kCascadePassNames[ShadowOutput::kCascadeCount]{
			u8"ShadowCascade0", u8"ShadowCascade1", u8"ShadowCascade2", u8"ShadowCascade3" };
	}

	CascadedShadowRenderer::CascadedShadowRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// depth-only PSO。面の扱いは 3 種(片面は表面だけが影を落とす。ShadowDrawSupport.h)、パンケーキング
		// (depthClipEnable=false)、slope-scaled バイアスはラスタライザで掛ける(標準 Z なので正)。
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
		desc.debugName = u8"ShadowDepthPipeline";
		_pipelines = CreateShadowPipelineSet(psoCache, desc);

		// ---- SDSM: 深度 min/max リダクション(CS)と readback リング。 ----
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc csDesc{};
			csDesc.computeShader = shaders.GetBytecode("Passes.DepthReduce", entryPoint);
			csDesc.debugName = debugName;
			return psoCache.GetOrCreate(csDesc);
		};
		_reduceInitPipeline = makeComputePipeline("CsDepthReduceInit", u8"SdsmReduceInitPipeline");
		_reducePipeline = makeComputePipeline("CsDepthReduce", u8"SdsmReducePipeline");
		// バッファは初回使用時に遅延生成する(GetOrCreateSdsmState。SDSM off なら作られない)。

		// 真 SDSM(GPU カスケードフィット)。フィットバッファも初回使用時に遅延生成。
		{
			rhi::ComputePipelineDesc fitDesc{};
			fitDesc.computeShader = shaders.GetBytecode("Passes.ShadowCascadeFit", "CsShadowCascadeFit");
			fitDesc.debugName = u8"ShadowCascadeFitPipeline";
			_fitPipeline = psoCache.GetOrCreate(fitDesc);
		}

		// メッシュレットシャドウの二相オクルージョン用 HZB 生成(Max 縮小)。カスケード毎に別実体
		// (SpdPass の atomic バッファは同一グラフ内で二重 import できない)。
		for (std::unique_ptr<HzbPass>& hzb : _cascadeHzbPasses)
		{
			hzb = std::make_unique<HzbPass>(device, shaders, psoCache);
		}

		// 受光面再投影 HZB(r.Shadow.Meshlet.Occlusion 2)の clear/scatter/convert。
		{
			const auto makeReceiverPipeline = [&](const char* entryPoint, const char8_t* debugName)
			{
				rhi::ComputePipelineDesc csDesc{};
				csDesc.computeShader = shaders.GetBytecode("Passes.ShadowReceiverHzb", entryPoint);
				csDesc.debugName = debugName;
				return psoCache.GetOrCreate(csDesc);
			};
			_receiverClearPipeline = makeReceiverPipeline("CsReceiverClear", u8"ShadowReceiverClear");
			_receiverScatterPipeline = makeReceiverPipeline("CsReceiverScatter", u8"ShadowReceiverScatter");
			_receiverConvertPipeline = makeReceiverPipeline("CsReceiverConvert", u8"ShadowReceiverConvert");
			_receiverMarkBoundsPipeline = makeReceiverPipeline("CsReceiverMarkBounds", u8"ShadowReceiverMarkBounds");

			// 深度に無い受光面(半透明・水面)の印: 主ビューの深度に read-only でテスト(GreaterEqual = reverse-Z で不透明に
			// 隠れた画素を捨てる)し、色は書かず PS が格子へ UAV で印す。面の表裏とも受光面になりうるので cull しない
			// (余分に印すのは保守側)。VS は頂点の経路ごと(ShadowReceiverPacketKind)、PS は共有。
			const auto makeMarkPipeline = [&](const char* vsModule, const char* vsEntry, const char8_t* debugName)
			{
				rhi::GraphicsPipelineDesc markDesc{};
				markDesc.vertexShader = shaders.GetBytecode(vsModule, vsEntry);
				markDesc.pixelShader = shaders.GetBytecode("Passes.ShadowReceiverHzb", "PsReceiverMark");
				markDesc.topology = rhi::PrimitiveTopology::TriangleList;
				markDesc.raster.cullMode = rhi::CullMode::None;
				markDesc.depthStencil.depthTestEnable = true;
				markDesc.depthStencil.depthWriteEnable = false;
				markDesc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual; // reverse-Z(シーン深度は書かない)
				markDesc.numColorTargets = 0;
				markDesc.depthFormat = kGBufferDepthFormat;
				markDesc.debugName = debugName;
				return psoCache.GetOrCreate(markDesc);
			};
			_receiverMarkMeshPipeline = makeMarkPipeline("Passes.ShadowReceiverHzb", "VsReceiverMarkMesh", u8"ShadowReceiverMarkMesh");
			_receiverMarkWaterDisplacedPipeline = makeMarkPipeline("Passes.RiverForward", "VsRiverReceiverMark",
				u8"ShadowReceiverMarkWaterDisplaced");
		}

		// ---- 影のキャッシュ(Docs/Design/ShadowCache.md §3.3): 展開(全画面の PS が SV_Depth を書く。深度テスト ALWAYS = クリアの上へ
		//      そのまま置く)・書き戻し・汚れたタイルの合成 HZB。 ----
		{
			rhi::GraphicsPipelineDesc expand{};
			expand.vertexShader = shaders.GetBytecode("Passes.ShadowCache", "VsShadowCacheExpand");
			expand.pixelShader = shaders.GetBytecode("Passes.ShadowCache", "PsShadowCacheExpand");
			expand.topology = rhi::PrimitiveTopology::TriangleList;
			expand.raster.cullMode = rhi::CullMode::None;
			expand.depthStencil.depthTestEnable = true;
			expand.depthStencil.depthWriteEnable = true;
			expand.depthStencil.depthCompareOp = rhi::CompareOp::Always;
			expand.numColorTargets = 0;
			expand.depthFormat = rhi::TextureFormat::D32_Float;
			expand.debugName = u8"ShadowCacheExpand";
			_cacheExpandPipeline = psoCache.GetOrCreate(expand);
			const auto makeCachePipeline = [&](const char* entryPoint, const char8_t* debugName)
			{
				rhi::ComputePipelineDesc csDesc{};
				csDesc.computeShader = shaders.GetBytecode("Passes.ShadowCache", entryPoint);
				csDesc.debugName = debugName;
				return psoCache.GetOrCreate(csDesc);
			};
			_cacheWritebackPipeline = makeCachePipeline("CsShadowCacheWriteback", u8"ShadowCacheWriteback");
			_cacheTileHzbPipeline = makeCachePipeline("CsShadowCacheTileHzb", u8"ShadowCacheTileHzb");
		}
	}

	CascadedShadowRenderer::~CascadedShadowRenderer()
	{
		if (_fitBuffer.IsValid()) { _device.DestroyBuffer(_fitBuffer); }
		if (_sdsmState.readback.IsValid()) { _device.DestroyBuffer(_sdsmState.readback); }
		if (_sdsmState.minMax.IsValid()) { _device.DestroyBuffer(_sdsmState.minMax); }
	}

	CascadedShadowRenderer::SdsmViewState& CascadedShadowRenderer::GetOrCreateSdsmState()
	{
		if (_sdsmState.minMax.IsValid())
		{
			return _sdsmState;
		}

		SdsmViewState state{};
		rhi::BufferDesc minMaxDesc{};
		minMaxDesc.sizeInBytes = 8; // uint×2(minBits/maxBits)
		// ShaderResource は真 SDSM(GPU フィット CS が同フレームで直読み)用。CPU 経路は CopySrc のみ使う。
		minMaxDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::ShaderResource;
		minMaxDesc.memory = rhi::MemoryAccess::GpuOnly;
		minMaxDesc.debugName = u8"SdsmDepthMinMax";
		state.minMax = _device.CreateBuffer(minMaxDesc);

		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = 8ull * rhi::MaxFramesInFlight; // フレームリング(スロット=frameIndex % N)
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"SdsmDepthMinMaxReadback";
		state.readback = _device.CreateBuffer(readbackDesc);

		_sdsmState = state;
		return _sdsmState;
	}

	void CascadedShadowRenderer::AddDepthReducePasses(RenderGraph& graph, RGTextureHandle sceneDepth, const RenderView& view)
	{
		if (!_settings.sdsm)
		{
			return;
		}
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		const uint64_t frameIndex{ view.GetFrameIndex() };
		SdsmViewState& state{ GetOrCreateSdsmState() };
		state.slotFrameStamp[frameIndex % rhi::MaxFramesInFlight] = frameIndex + 1;

		const RGBufferHandle minMax{ graph.ImportBuffer(u8"SdsmDepthMinMax", state.minMax,
			_device.GetBufferDesc(state.minMax), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::CopySrc) };

		// ---- 初期化(min=FLT_MAX / max=0)。 ----
		struct InitPassData
		{
			RGBufferWriteAccess buffer{};
		};
		[[maybe_unused]] const InitPassData& init{ graph.AddComputePass<InitPassData>(
			u8"SdsmReduceInit",
			[&](ComputePassBuilder& builder, InitPassData& passData)
			{
				passData.buffer = builder.Write(minMax, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reduceInitPipeline](
				const RenderGraphRegistry& registry, const InitPassData& passData, rhi::CommandContext& commandContext)
			{
				shadowgen::gDepthReduceCB constants{};
				constants.outputUavIndex = registry.GetUavIndex(passData.buffer);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		// ---- リダクション本体(16×16 グループで groupshared 縮約 → グローバル atomic)。 ----
		struct ReducePassData
		{
			RGTextureSRV depth{};
			RGBufferWriteAccess buffer{};
		};
		[[maybe_unused]] const ReducePassData& reduce{ graph.AddComputePass<ReducePassData>(
			u8"SdsmReduce",
			[&](ComputePassBuilder& builder, ReducePassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.buffer = builder.ReadWrite(minMax, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reducePipeline, width, height](
				const RenderGraphRegistry& registry, const ReducePassData& passData, rhi::CommandContext& commandContext)
			{
				shadowgen::gDepthReduceCB constants{};
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				constants.outputUavIndex = registry.GetUavIndex(passData.buffer);
				constants.width = width;
				constants.height = height;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			}) };

		// ---- readback リングの今フレームスロットへコピー(読み出しは MaxFramesInFlight 後の build 時)。 ----
		struct ReadbackPassData
		{
			RGBufferReadAccess buffer{};
		};
		(void)graph.AddComputePass<ReadbackPassData>(
			u8"SdsmReadback",
			[&](ComputePassBuilder& builder, ReadbackPassData& passData)
			{
				passData.buffer = builder.Read(minMax, rhi::PipelineAccess::CopySrc);
				builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
			},
			[readback = state.readback, slotOffset = (frameIndex % rhi::MaxFramesInFlight) * 8ull](
				const RenderGraphRegistry& registry, const ReadbackPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.CopyBuffer(readback, slotOffset, registry.GetBuffer(passData.buffer), 0, 8);
			});
	}

	bool CascadedShadowRenderer::TryReadVisibleRange(uint64_t frameIndex, const CascadeFitParams& fitParams,
		float& outMinDistance, float& outMaxDistance) const
	{
		if (frameIndex < rhi::MaxFramesInFlight)
		{
			return false; // リング一周前は未確定(初期値ゼロ)
		}
		if (!_sdsmState.readback.IsValid())
		{
			return false; // リダクションはまだ走っていない
		}
		// このスロットが「ちょうど MaxFramesInFlight 前のフレーム」のリダクション結果か(stamp で検証)。
		// GPU フィットに切り替えていた等でその周回のリダクションが無ければ古い結果 = 使わない。
		if (_sdsmState.slotFrameStamp[frameIndex % rhi::MaxFramesInFlight] != (frameIndex - rhi::MaxFramesInFlight) + 1)
		{
			return false;
		}
		const void* mapped{ _device.GetMappedAddress(_sdsmState.readback) };
		if (mapped == nullptr)
		{
			return false;
		}
		// このスロットは MaxFramesInFlight 前のフレームが書いたもの(BeginFrame が GPU 完了を待機済み)。
		// 今フレームの copy は build より後に実行されるので読み出しと競合しない。
		const uint64_t slot{ frameIndex % rhi::MaxFramesInFlight };
		uint32_t bits[2];
		std::memcpy(bits, static_cast<const uint8_t*>(mapped) + slot * 8, sizeof(bits));
		if (bits[1] == 0 || bits[0] == 0x7F7FFFFFu)
		{
			return false; // ジオメトリ無し(初期値のまま)
		}
		float minDepth, maxDepth;
		std::memcpy(&minDepth, &bits[0], sizeof(minDepth));
		std::memcpy(&maxDepth, &bits[1], sizeof(maxDepth));
		if (minDepth <= 0.0f || maxDepth <= 0.0f)
		{
			return false;
		}
		if (fitParams.orthographic)
		{
			// 正射影(線形 reverse-Z): view 距離 = far - depth × (far - near)。max(depth) = 最近、min(depth) = 最遠。
			const float range{ fitParams.orthoFar - fitParams.orthoNear };
			outMinDistance = fitParams.orthoFar - maxDepth * range;
			outMaxDistance = fitParams.orthoFar - minDepth * range;
			return outMinDistance < outMaxDistance;
		}
		// reverse-Z(無限遠): view 距離 = near / depth。max(depth) = 最近、min(depth) = 最遠。
		outMinDistance = fitParams.nearPlane / maxDepth;
		outMaxDistance = fitParams.nearPlane / minDepth;
		return outMinDistance < outMaxDistance;
	}

	RGBufferHandle CascadedShadowRenderer::AddGpuFitPasses(RenderGraph& graph, const RGTextureHandle sceneDepth,
		const RenderView& mainView, const CascadeFitParams& fitParams)
	{
		// ---- 永続フィットバッファ(初回遅延生成)。ヒステリシス状態(+1024)がフレームを跨いで居座る。 ----
		const bool bufferCreatedThisFrame{ !_fitBuffer.IsValid() };
		if (bufferCreatedThisFrame)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = 256ull * ShadowOutput::kCascadeCount + 16; // +16 = ヒステリシス状態
			// CopySrc はテスト/デバッグの readback 用(1KB なので常時付与のコストは無い)。
			desc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopySrc;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"ShadowCascadeFitBuffer";
			_fitBuffer = _device.CreateBuffer(desc);
		}
		// 最終状態 = 消費側の合成読み(カリング CS / MS(NonPixel)/ ライティング / レガシー b1 root CBV)。
		const rhi::PipelineAccess steadyAccess{ rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel
			| rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::CbvGraphics };
		const RGBufferHandle fit{ graph.ImportBuffer(u8"ShadowCascadeFit", _fitBuffer,
			_device.GetBufferDesc(_fitBuffer), _fitBufferAccess, steadyAccess) };
		_fitBufferAccess = steadyAccess;

		// ---- 今フレームのシーン深度を min/max リダクション(readback 無し = 同フレーム消費)。 ----
		SdsmViewState& state{ GetOrCreateSdsmState() };
		const RGBufferHandle minMax{ graph.ImportBuffer(u8"SdsmDepthMinMax", state.minMax,
			_device.GetBufferDesc(state.minMax), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute) };

		struct InitPassData
		{
			RGBufferWriteAccess buffer{};
		};
		graph.AddComputePass<InitPassData>(u8"SdsmReduceInit",
			[&](ComputePassBuilder& builder, InitPassData& passData)
			{
				passData.buffer = builder.Write(minMax, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reduceInitPipeline](
				const RenderGraphRegistry& registry, const InitPassData& passData, rhi::CommandContext& commandContext)
			{
				shadowgen::gDepthReduceCB constants{};
				constants.outputUavIndex = registry.GetUavIndex(passData.buffer);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});

		struct ReducePassData
		{
			RGTextureSRV depth{};
			RGBufferWriteAccess buffer{};
		};
		graph.AddComputePass<ReducePassData>(u8"SdsmReduce",
			[&](ComputePassBuilder& builder, ReducePassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.buffer = builder.ReadWrite(minMax, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reducePipeline, width = mainView.GetWidth(), height = mainView.GetHeight()](
				const RenderGraphRegistry& registry, const ReducePassData& passData, rhi::CommandContext& commandContext)
			{
				shadowgen::gDepthReduceCB constants{};
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				constants.outputUavIndex = registry.GetUavIndex(passData.buffer);
				constants.width = width;
				constants.height = height;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			});

		// ---- フィット CS(1 スレッド): 可視レンジ+ヒステリシス+分割+球フィット+スナップを GPU 上で
		//      完結させ、行列/texel/split/平面をフィットバッファへ書く(CPU 実装の忠実移植)。 ----
		struct FitPassData
		{
			RGBufferReadAccess minMax{};
			RGBufferWriteAccess fit{};
		};
		graph.AddComputePass<FitPassData>(u8"ShadowCascadeGpuFit",
			[&](ComputePassBuilder& builder, FitPassData& passData)
			{
				passData.minMax = builder.Read(minMax, rhi::PipelineAccess::SrvCompute);
				// ヒステリシス状態(+1024)を読み書きするため ReadWrite。
				passData.fit = builder.ReadWrite(fit, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _fitPipeline, fitParams, settings = _settings, bufferCreatedThisFrame](
				const RenderGraphRegistry& registry, const FitPassData& passData, rhi::CommandContext& commandContext)
			{
				// ライト方向はシェーダ側で正規化しない契約(CPU 版 FitCascades と同じくここで正規化)。
				Vector3f lightDir{ fitParams.lightDirection };
				const float lightLen{ std::sqrt(lightDir.GetX() * lightDir.GetX()
					+ lightDir.GetY() * lightDir.GetY() + lightDir.GetZ() * lightDir.GetZ()) };
				if (lightLen > 1e-6f)
				{
					lightDir = Vector3f{ lightDir.GetX() / lightLen, lightDir.GetY() / lightLen, lightDir.GetZ() / lightLen };
				}
				shadowgen::gCascadeFitCB constants{};
				constants.cameraPosition = fitParams.cameraPosition;
				constants.nearPlane = fitParams.nearPlane;
				constants.cameraForward = fitParams.cameraForward;
				constants.tanHalfFovX = fitParams.tanHalfFovX;
				constants.cameraRight = fitParams.cameraRight;
				constants.tanHalfFovY = fitParams.tanHalfFovY;
				constants.cameraUp = fitParams.cameraUp;
				constants.farPlane = settings.distance;
				constants.lightDirection = lightDir;
				constants.splitLambda = settings.splitLambda;
				constants.casterMargin = settings.casterMargin;
				constants.resolution = static_cast<float>(settings.resolution);
				constants.minMaxSrv = registry.GetSrvIndex(passData.minMax);
				constants.fitUav = registry.GetUavIndex(passData.fit);
				// 生成フレームはバッファ中身が未定義 = ヒステリシス状態を信用させない。
				constants.resetHistory = bufferCreatedThisFrame ? 1u : 0u;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});

		return fit;
	}

	ShadowOutput CascadedShadowRenderer::AddPasses(RenderGraph& graph, const RenderView& mainView,
		const Vector3f& lightDirection, Span<const DrawPacket> packets,
		const MeshletShadowContext* meshlet, const RGTextureHandle gpuFitSceneDepth)
	{
		ShadowOutput output{};

		// ---- カメラ基底・near・tanHalf を抽出(純データ化。フィットは ShadowCascadeFit へ委譲)。 ----
		CascadeFitParams fitParams{};
		if (!BuildCascadeFitParams(mainView, lightDirection, fitParams))
		{
			return output; // 射影/near 未設定
		}
		// 正射影: 平行投影に前後の別は無い(カメラ平面の背後も描く)ので、既定レンジはカメラ平面を中心に
		// ±shadow distance(射影の [near, far] でクリップ)。透視は [near, shadow distance]。
		const float nearPlane{ fitParams.orthographic
			? std::fmax(-_settings.distance, fitParams.orthoNear) : fitParams.nearPlane };
		const float farPlane{ fitParams.orthographic
			? std::fmin(_settings.distance, fitParams.orthoFar) : _settings.distance };
		if (farPlane <= nearPlane)
		{
			return output;
		}

		// ---- 真 SDSM(GPU フィット・遅延ゼロ): 今フレームのシーン深度をその場でリダクション →
		//      フィット CS が行列一式を GPU バッファへ書く。CPU はカスケード行列を**一切知らない**
		//      (cascades/splits は未充填のまま。消費側は全員フィットバッファを読む)。 ----
		// フィット CS(ShadowCascadeFit.slang)は透視(near/depth・tanHalf の隅)前提 = 正射影は CPU 経路。
		const bool gpuFit{ gpuFitSceneDepth.IsValid() && _settings.sdsm && !fitParams.orthographic };
		if (gpuFit)
		{
			output.gpuFit = true;
			output.fitBuffer = AddGpuFitPasses(graph, gpuFitSceneDepth, mainView, fitParams);
			output.nearPlane = nearPlane;
			output.count = ShadowOutput::kCascadeCount; // フィット CS は常に 4 カスケード書く

			// GPU フィットは履歴二相に非対応(前フレームの行列の対を CPU で持つ作り)= 常にマルチビュー融合可。
			// 受光面の再投影(mode 2)は対応: 散布もカリングもカスケード行列をフィットバッファから読む
			// (Docs/Design/ShadowReceiverReprojectionGpuFit.md)。
			MeshletCullOutputs gpuFitCullOutputs[ShadowOutput::kCascadeCount]{};
			if (meshlet != nullptr)
			{
				// async: カリングチェーン全体を compute キューへ(フィットバッファ/インスタンスの読みは
				// 追跡宣言済み = upload/フィット CS との edge は RenderGraph が張る)。
				const RenderGraph::AsyncComputeScope asyncScope{ graph, meshlet->asyncCompute };
				ReceiverHzbSet receivers{};
				if (meshlet->occlusionReproject)
				{
					// 受光面のスライス(r.Shadow.Meshlet.Occlusion.ReceiverSlices): GPU フィットは透視だけ = viewDepth = near / depth。
					// 符号で範囲を運ぶ(+ = スライス k と k + 1、− = k だけ = 検査用の負例)。
					const float sliceNearPlane{ meshlet->receiverSliceMode == 0 ? 0.0f
						: (meshlet->receiverSliceMode == 2 ? -nearPlane : nearPlane) };
					receivers = AddReceiverHzbPasses(graph, *meshlet, output.count, nullptr, output.fitBuffer, sliceNearPlane);
				}
				MeshletCullViewParams cullViews[ShadowOutput::kCascadeCount]{};
				for (uint32_t cascade{ 0 }; cascade < output.count; ++cascade)
				{
					cullViews[cascade] = BuildCascadeCullView(*meshlet, cascade, output.cascades[cascade],
						output.fitBuffer, receivers.valid ? &receivers : nullptr);
				}
				meshlet->cullPass->AddMultiViewPasses(graph, *meshlet->scene,
					Span<const MeshletCullViewParams>{ cullViews, output.count }, gpuFitCullOutputs);
			}

			// SW 深度は全カスケードで 1 枚(最初に SW を使うカスケードで作り、1 回だけクリア。Docs/Design/ShadowSwRasterSpeedup.md §5)。
			MeshletShadowSw swTarget{};
			for (uint32_t cascade{ 0 }; cascade < output.count; ++cascade)
			{
				CascadeMeshletState meshletState{};
				meshletState.cull = gpuFitCullOutputs[cascade];
				// Masked のビン分け(影のパスの前。各 Masked のバケットは自分のクラスタだけを起動する)。
				const MeshletShadowBins maskedBins{ (meshlet != nullptr && meshletState.cull.capacity > 0)
					? meshlet->shadowPass->AddBinPasses(graph, *meshlet->scene, meshletState.cull, meshletState.cull.meshDispatchArgs)
					: MeshletShadowBins{} };
				if (meshlet != nullptr && meshlet->stats != nullptr && cascade < 4u)
				{
					meshlet->stats->AddCount(graph, *meshlet->scene, meshletState.cull, meshletState.cull.meshDispatchArgs, false,
						meshletState.cull.swDispatchArgs.IsValid(), static_cast<MeshletStats::Slot>(static_cast<uint32_t>(MeshletStats::Slot::Cascade0) + cascade));
				}
				// r.Shadow.Meshlet.SwRaster: 不透明を SW ラスタ(GPU フィット = 行列はフィットバッファ)。
				const bool useSw{ meshlet != nullptr && meshlet->swRaster && meshletState.cull.capacity > 0
					&& meshletState.cull.swDispatchArgs.IsValid() };
				if (useSw && !swTarget.IsValid())
				{
					swTarget = meshlet->shadowPass->CreateSwTarget(graph, _settings.resolution, _settings.resolution);
				}
				const MeshletShadowSw swRaster{ useSw
					? meshlet->shadowPass->AddSwRasterPasses(graph, *meshlet->scene, meshletState.cull, Matrix44f::Identity,
						swTarget, output.fitBuffer, cascade * 256u)
					: MeshletShadowSw{} };

				rhi::TextureDesc depthDesc{};
				depthDesc.width = _settings.resolution;
				depthDesc.height = _settings.resolution;
				depthDesc.format = rhi::TextureFormat::D32_Float;
				depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
				depthDesc.clearDepth = 1.0f; // 標準 Z: far=1 でクリア
				const RGTextureHandle shadowMap{ graph.CreateTexture(u8"ShadowCascade", depthDesc) };

				struct GpuFitShadowPassData
				{
					RGTextureHandle depth{};
					Span<const DrawPacket> packets{};
					MeshletShadowDraw meshletDraw{};
					RGBufferReadAccess fit{}; // b1 root CBV(レガシー packet)+ MS のフィット読み
				};
				const GpuFitShadowPassData& pass{ graph.AddRasterPass<GpuFitShadowPassData>(
					kCascadePassNames[cascade],
					[&](RasterPassBuilder& builder, GpuFitShadowPassData& passData)
					{
						passData.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap),
							rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
						passData.packets = packets;
						// レガシー packet の b1 はフィットバッファの cascade ブロックを直指しする
						// (VsShadowDepth は viewProj(offset 0)しか読まない)。root CBV 読みのバリア =
						// CbvGraphics(このために追加した専用アクセス)。
						passData.fit = builder.Read(output.fitBuffer, rhi::PipelineAccess::CbvGraphics);
						if (meshlet != nullptr && meshletState.cull.capacity > 0)
						{
							passData.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene,
								meshletState.cull, output.fitBuffer, cascade * 256u, meshlet->material, maskedBins, swRaster);
						}
					},
					[pipelines = _pipelines, device = &_device, fitBuffer = _fitBuffer, cascade,
						meshletShadow = meshlet != nullptr ? meshlet->shadowPass : nullptr](
						const RenderGraphRegistry& registry, const GpuFitShadowPassData& passData, rhi::CommandContext& commandContext)
					{
						commandContext.SetPipeline(pipelines.Get(ShadowCullVariant::SingleSided));
						SetShaderConstants(commandContext, ShaderConstantSlot::View, device->GetGpuAddress(fitBuffer, cascade * 256ull));
						// Masked packet は自前 PSO(マスク discard 入り depth)を尊重し、洗い済み packet は面の扱いの種類の
						// 共通 PSO で描く。b1 は root CBV = PSO 差し替えを跨いで保持される。
						ExecuteShadowPackets(commandContext, pipelines, passData.packets, ShadowPacketMode::HonorMasked);
						if (meshletShadow != nullptr)
						{
							// viewProj 引数は未使用(MS は cascadeFitSrv からフィット行列を読む)。
							meshletShadow->ExecuteDepth(registry, passData.meshletDraw, commandContext, Matrix44f::Identity);
						}
					}) };
				output.maps[cascade] = pass.depth;
			}
			return output;
		}

		// ---- SDSM: 深度リダクション(MaxFramesInFlight 遅延)の可視レンジへ分割をタイトフィット。 ----
		// 指数ステップ(×1.2)で量子化してレンジをフレーム間で安定させる(テクセルスナップと併せて
		// ちらつき防止。生の min/max を使うと毎フレーム球半径が変わりスナップが無効化される)。
		float rangeNear{ nearPlane };
		float rangeFar{ farPlane };
		if (_settings.sdsm)
		{
			float visibleMin{ 0.0f };
			float visibleMax{ 0.0f };
			if (TryReadVisibleRange(mainView.GetFrameIndex(), fitParams, visibleMin, visibleMax))
			{
				// ヒステリシス: 拡大(min 減少 / max 増加)は即時(影の欠けは許容しない)、縮小は
				// 10%/frame に制限。カーテン通過などで視界が急変してもカスケードが 1 フレームで跳ばない。
				SdsmViewState& state{ GetOrCreateSdsmState() };
				if (state.rangeValid)
				{
					visibleMin = std::fmin(visibleMin, state.smoothedMin * 1.10f);
					visibleMax = std::fmax(visibleMax, state.smoothedMax * 0.90f);
				}
				state.smoothedMin = visibleMin;
				state.smoothedMax = visibleMax;
				state.rangeValid = true;

				if (fitParams.orthographic)
				{
					// 正射影は距離が負にもなる(log 量子化不可)。線形ステップ(shadow distance の 1/32)で量子化。
					const float step{ std::fmax(_settings.distance / 32.0f, 1.0e-3f) };
					visibleMin = std::floor(visibleMin / step) * step;
					visibleMax = std::ceil(visibleMax / step) * step;
					rangeNear = std::fmax(visibleMin, nearPlane);
					rangeFar = std::fmin(std::fmax(visibleMax, rangeNear + step), farPlane);
				}
				else
				{
					const float step{ std::log(1.2f) };
					visibleMin = std::exp(std::floor(std::log(std::fmax(visibleMin, nearPlane)) / step) * step);
					visibleMax = std::exp(std::ceil(std::log(std::fmax(visibleMax, visibleMin)) / step) * step);
					rangeNear = std::fmax(visibleMin, nearPlane);
					rangeFar = std::fmin(std::fmax(visibleMax, rangeNear * 1.5f), farPlane);
				}
				if (rangeFar <= rangeNear)
				{
					rangeNear = nearPlane;
					rangeFar = farPlane; // クランプが衝突(極端な近距離のみ等)はフォールバック
				}
			}
		}

		// ---- 分割 + 安定化フィット(純関数へ委譲。分割スキームとスフィア・フィット/テクセルスナップ)。 ----
		const ShadowCascadeFitSettings fitSettings{ _settings.resolution, _settings.splitLambda, _settings.casterMargin };
		// SDSM でタイト化しているときはガードカスケード(readback 遅延中の範囲外受光面を最終段が救う)。
		const CascadeFitOutput fit{ FitCascades(fitParams, fitSettings, rangeNear, rangeFar, farPlane) };
		if (fit.count == 0)
		{
			return output; // フィット不能(不正な入力)
		}
		output.nearPlane = fitParams.nearPlane;
		if (fitParams.orthographic)
		{
			output.orthoFar = fitParams.orthoFar;
			output.orthoRange = fitParams.orthoFar - fitParams.orthoNear;
		}
		output.rangeNear = fit.rangeNear;
		for (uint32_t i{ 0 }; i < fit.count; ++i)
		{
			output.splits[i] = fit.splits[i]; // シェーダのカスケード選択(ビュー深度 vs 分割距離)用
		}

		// ---- 受光面再投影 HZB(r.Shadow.Meshlet.Occlusion 2): 全カスケード行列が確定したここで
		//      1 回だけ積む(シーン深度→カスケード空間の散布+SPD。単相・履歴なし)。 ----
		ReceiverHzbSet receivers{};
		// ---- マルチコンテキスト一括カリング(GDC2026 Anvil p41 型): 履歴二相(mode 1)以外は
		//      全カスケードのカリングチェーンを 1 セットのパスへ融合(バリア/パイプライン切替 1/4)。
		//      履歴二相はカスケード毎の HistoryTexture import + 相2 があるため従来経路のまま。 ----
		const bool multiCull{ meshlet != nullptr && !meshlet->occlusionEnabled };
		// async(r.Shadow.Meshlet.Async): 受光面 HZB(シーン深度 → 散布 → SPD)とマルチビューカリングを
		// compute キューへ。シーン深度の読み(SrvCompute)は追跡 = グラフィックス側 handoff + wait edge、
		// 出力(可視リスト/args)はシャドウラスタ(graphics)が読む = compute→graphics の edge が張られる。
		const RenderGraph::AsyncComputeScope asyncScope{ graph, meshlet != nullptr && meshlet->asyncCompute && multiCull };
		if (meshlet != nullptr && meshlet->occlusionReproject)
		{
			receivers = AddReceiverHzbPasses(graph, *meshlet, fit.count, fit.viewProj);
		}
		MeshletCullOutputs multiCullOutputs[ShadowOutput::kCascadeCount]{};
		if (multiCull)
		{
			MeshletCullViewParams cullViews[ShadowOutput::kCascadeCount]{};
			for (uint32_t cascade{ 0 }; cascade < fit.count; ++cascade)
			{
				output.cascades[cascade].viewProj = fit.viewProj[cascade];
				output.cascades[cascade].texelWorldSize = fit.texelWorldSize[cascade];
				cullViews[cascade] = BuildCascadeCullView(*meshlet, cascade, output.cascades[cascade],
					RGBufferHandle{}, receivers.valid ? &receivers : nullptr);
			}
			meshlet->cullPass->AddMultiViewPasses(graph, *meshlet->scene,
				Span<const MeshletCullViewParams>{ cullViews, fit.count }, multiCullOutputs);
		}

		// SW 深度は全カスケードで 1 枚(最初に SW を使うカスケードで作り、1 回だけクリア。Docs/Design/ShadowSwRasterSpeedup.md §5)。
		MeshletShadowSw swTarget{};
		for (uint32_t cascade{ 0 }; cascade < fit.count; ++cascade)
		{
			output.cascades[cascade].viewProj = fit.viewProj[cascade];
			output.cascades[cascade].texelWorldSize = fit.texelWorldSize[cascade];

			// ---- メッシュレット GPU 駆動: カスケードのライト空間カリング(+二相オクルージョンの相1)。
			//      ラスタは下の深度パス内で追記し、相2 は AddCascadeMeshletPhase2 が張る。 ----
			CascadeMeshletState meshletState{};
			if (multiCull)
			{
				meshletState.cull = multiCullOutputs[cascade];
			}
			else
			{
				meshletState = AddCascadeMeshletCull(graph, mainView, meshlet, cascade, output.cascades[cascade],
					RGBufferHandle{}, receivers.valid ? &receivers : nullptr);
			}

			// Masked のビン分け(影のパスの前。各 Masked のバケットは自分のクラスタだけを起動する)。
			const MeshletShadowBins maskedBins{ (meshlet != nullptr && meshletState.cull.capacity > 0)
				? meshlet->shadowPass->AddBinPasses(graph, *meshlet->scene, meshletState.cull, meshletState.cull.meshDispatchArgs)
				: MeshletShadowBins{} };
			if (meshlet != nullptr && meshlet->stats != nullptr && cascade < 4u)
			{
				meshlet->stats->AddCount(graph, *meshlet->scene, meshletState.cull, meshletState.cull.meshDispatchArgs, false,
					meshletState.cull.swDispatchArgs.IsValid(), static_cast<MeshletStats::Slot>(static_cast<uint32_t>(MeshletStats::Slot::Cascade0) + cascade));
			}
			// r.Shadow.Meshlet.SwRaster: 不透明を SW ラスタ。
			const bool useSw{ meshlet != nullptr && meshlet->swRaster && meshletState.cull.capacity > 0
				&& meshletState.cull.swDispatchArgs.IsValid() };
			if (useSw && !swTarget.IsValid())
			{
				swTarget = meshlet->shadowPass->CreateSwTarget(graph, _settings.resolution, _settings.resolution);
			}
			const MeshletShadowSw swRaster{ useSw
				? meshlet->shadowPass->AddSwRasterPasses(graph, *meshlet->scene, meshletState.cull,
					output.cascades[cascade].viewProj, swTarget)
				: MeshletShadowSw{} };

			// ---- 深度パス: b1(カスケード viewProj)を確保し、洗い済み packet をパス側 set-once で実行。 ----
			const rhi::GpuVirtualAddress cascadeViewConstants{
				AllocateShadowViewConstants(_device, output.cascades[cascade].viewProj) };

			rhi::TextureDesc depthDesc{};
			depthDesc.width = _settings.resolution;
			depthDesc.height = _settings.resolution;
			depthDesc.format = rhi::TextureFormat::D32_Float;
			depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			depthDesc.clearDepth = 1.0f; // 標準 Z: far=1 でクリア
			const RGTextureHandle shadowMap{ graph.CreateTexture(u8"ShadowCascade", depthDesc) };

			struct ShadowPassData
			{
				RGTextureHandle depth{};
				Span<const DrawPacket> packets{};
				MeshletShadowDraw meshletDraw{};
			};
			const ShadowPassData& pass{ graph.AddRasterPass<ShadowPassData>(
				kCascadePassNames[cascade],
				[&](RasterPassBuilder& builder, ShadowPassData& passData)
				{
					passData.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
					passData.packets = packets;
					if (meshlet != nullptr && meshletState.cull.capacity > 0)
					{
						passData.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene, meshletState.cull,
							RGBufferHandle{}, 0u, meshlet->material, maskedBins, swRaster);
					}
				},
				[pipelines = _pipelines, cascadeViewConstants,
					meshletShadow = meshlet != nullptr ? meshlet->shadowPass : nullptr,
					cascadeViewProj = output.cascades[cascade].viewProj](
					const RenderGraphRegistry& registry, const ShadowPassData& passData, rhi::CommandContext& commandContext)
				{
					commandContext.SetPipeline(pipelines.Get(ShadowCullVariant::SingleSided)); // depth-only PSO(洗い済み packet 共通)
					SetShaderConstants(commandContext, ShaderConstantSlot::View, cascadeViewConstants);   // b1 = このカスケードのライト viewProj
					// Masked packet は自前 PSO(マスク discard 入り depth)を尊重し、洗い済み packet は面の扱いの種類の
					// 共通 PSO で描く。
					ExecuteShadowPackets(commandContext, pipelines, passData.packets, ShadowPacketMode::HonorMasked);
					// メッシュレット GPU 駆動の追記(同一パス内 = Load/Store 往復なし。深度 Less で正しく合成)。
					if (meshletShadow != nullptr)
					{
						meshletShadow->ExecuteDepth(registry, passData.meshletDraw, commandContext, cascadeViewProj);
					}
				}) };
			output.maps[cascade] = pass.depth;

			AddCascadeMeshletPhase2(graph, meshlet, cascade, output.cascades[cascade], pass.depth, meshletState);
		}

		output.count = fit.count;
		return output;
	}

	MeshletCullViewParams CascadedShadowRenderer::BuildCascadeCullView(const MeshletShadowContext& meshlet,
		const uint32_t cascade, const ShadowCascade& cascadeData, const RGBufferHandle fitBuffer,
		const ReceiverHzbSet* receivers) const
	{
		MeshletCullViewParams cullView{};
		// 深度だけのビュー = スロットの順序に依らない(同じ深度なら同じ値が残る)= 順序なしの確保でスキャンと二分探索を省く。
		cullView.unorderedSlots = meshlet.unorderedSlots;
		cullView.hierarchyCull = meshlet.hierarchyCull;
		cullView.hierarchyNodeOcclusion = meshlet.hierarchyNodeOcclusion;
		if (fitBuffer.IsValid())
		{
			// 真 SDSM(GPU フィット): 平面/lodScale は CPU に無い(同フレームのフィット CS が書く)。
			// カリング CS がフィットバッファの cascade ブロックから読む(near 無効化=パンケーキング整合は
			// フィット CS 側の平面構築が織り込み済み)。
			cullView.cascadeFit = fitBuffer;
			cullView.cascadeFitOffsetBytes = cascade * 256u;
		}
		else
		{
			// near 平面は無効化(パンケーキング対象のキャスターをカリングで落とさない。落とすと SDSM で
			// Z レンジが動く高速移動中にカーテン等の影が一瞬消える)。
			BuildMeshletShadowFrustumPlanes(cascadeData.viewProj, cullView.frustumPlanes);
			// 誤差[world] × (1/texelWorldSize) = 誤差[シャドウテクセル]。遠いカスケードほどテクセルが
			// 大きい = 粗い LOD が選ばれる(シャドウ解像度に意味のある頂点だけ描く)。
			cullView.lodScale = cascadeData.texelWorldSize > 0.0f ? 1.0f / cascadeData.texelWorldSize : 0.0f;
		}
		cullView.orthoLod = true; // 平行投影 = 距離不変の LOD 誤差
		cullView.coneCullEnabled = false; // CullMode::None(片面キャスターを拾う)と整合
		// Masked のスロットもここで拾う(インスタンスごとは除外しない)。Masked の深度はバケット毎の Masked 影 MS が描き、
		// 影 PSO の無い Masked のサブメッシュだけ CPU 側の従来経路が描く(Docs/Design/MeshletShadowMasked.md §3.1)。
		cullView.lodPixelThreshold = meshlet.lodPixelThreshold;
		cullView.maskedLodPixelThreshold = meshlet.maskedLodPixelThreshold;
		cullView.clusterLodEnabled = meshlet.clusterLodEnabled;
		cullView.minContributionPx = meshlet.minContributionTexels; // 寄与カリング(シャドウテクセル)
		// r.Shadow.Meshlet.SwRaster: 投影半径(シャドウテクセル)の小さいクラスタを SW 担当へ振り分け、可視リストを
		// [HW 担当][SW 担当] に詰める(Masked は常に HW)。履歴二相(mode 1)は詰め方が違うので対象外。
		if (meshlet.swRaster && !meshlet.occlusionEnabled)
		{
			cullView.swPixelThreshold = meshlet.swPixelThreshold;
			cullView.swClustersPerGroup = kShadowSwClustersPerGroup; // 影の SW ラスタは 1 グループで 4 クラスタ
		}

		// ---- 受光面再投影オクルージョン(mode 2・単相): 今フレームのシーン深度から作った受光面 HZB
		//      (Max・標準 Z)でカリング。今フレームのデータ = 履歴も二相も不要(disocclusion ラグなし)。
		//      判定は既存の ortho プローブと同一(nearest > farthest = 可視受光面の全部より奥 = 影が見えない)。----
		if (receivers != nullptr && receivers->valid && cascade < ShadowOutput::kCascadeCount
			&& receivers->hzb[cascade].IsValid())
		{
			cullView.hzb = receivers->hzb[cascade];
			cullView.hzbWidth = receivers->hzbDim;
			cullView.hzbHeight = receivers->hzbDim;
			cullView.hzbMipCount = receivers->hzbLevels;
			cullView.occlusionEnabled = true;
			cullView.occlusionOrtho = true;
			cullView.occlusionMinHzbTexels = meshlet.occlusionMinHzbTexels;
			cullView.prevViewProj = cascadeData.viewProj; // 受光面 HZB は**今フレーム**のカスケード空間(GPU フィットではフィットバッファ)
			cullView.occlusionCurrentFrame = true;        // キャスターも今フレームの位置で判定する
		}
		return cullView;
	}

	CascadedShadowRenderer::CascadeMeshletState CascadedShadowRenderer::AddCascadeMeshletCull(
		RenderGraph& graph, const RenderView& mainView, const MeshletShadowContext* meshlet,
		const uint32_t cascade, const ShadowCascade& cascadeData, const RGBufferHandle fitBuffer,
		const ReceiverHzbSet* receivers)
	{
		CascadeMeshletState state{};
		if (meshlet == nullptr)
		{
			return state;
		}
		MeshletCullViewParams cullView{ BuildCascadeCullView(*meshlet, cascade, cascadeData, fitBuffer, receivers) };
		// ---- 二相オクルージョン(render-once)の相1: 前フレームの自カスケード HZB(Max・標準 Z)で
		//      カリングし occluded は退避(相2 = AddCascadeMeshletPhase2 が復活させる = 影が欠けない)。
		//      SDSM/テクセルスナップで行列は毎フレーム動く = 前フレーム行列を対で保存して再投影する。
		//      GPU フィット時は非対応(前フレーム行列が CPU に無い=再投影を組めない。既定 OFF の機能)。
		//      受光面再投影(mode 2 = BuildCascadeCullView が occlusion を設定済み)とは排他。 ----
		if (!cullView.occlusionEnabled
			&& meshlet->occlusionEnabled && !fitBuffer.IsValid() && cascade < ShadowOutput::kCascadeCount)
		{
			std::unique_ptr<HistoryTexture>& historySlot{ _shadowHzbHistories[cascade] };
			if (historySlot == nullptr)
			{
				historySlot = std::make_unique<HistoryTexture>(
					_device, u8"ShadowCascadeHzb", rhi::PipelineAccess::SrvCompute);
			}
			HistoryTexture& history{ *historySlot };
			state.hzbDim = HzbPass::HalfDimension(_settings.resolution);
			state.hzbLevels = HzbPass::ComputeLevelCount(_settings.resolution, _settings.resolution);
			rhi::TextureDesc hzbDesc{};
			hzbDesc.width = state.hzbDim;
			hzbDesc.height = state.hzbDim;
			hzbDesc.format = rhi::TextureFormat::R32_Float;
			hzbDesc.numMipLevels = static_cast<uint8_t>(state.hzbLevels);
			hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			state.hzb = history.Import(graph, hzbDesc, mainView.GetHistoryKey());
			state.prevState = &_prevCascadeStates[cascade];
			if (state.hzb.valid && state.prevState->valid)
			{
				cullView.hzb = state.hzb.prev;
				cullView.hzbWidth = state.hzbDim;
				cullView.hzbHeight = state.hzbDim;
				cullView.hzbMipCount = state.hzbLevels;
				cullView.occlusionEnabled = true;
				cullView.occlusionOrtho = true; // 標準 Z: Max 縮小 HZB・nearest > farthest 判定
				cullView.occlusionMinHzbTexels = meshlet->occlusionMinHzbTexels;
				cullView.prevViewProj = state.prevState->prevViewProj;
				cullView.twoPhaseDeferred = true;
				state.occlusionActive = true;
			}
		}
		state.cull = meshlet->cullPass->AddPasses(graph, *meshlet->scene, cullView);
		return state;
	}

	void CascadedShadowRenderer::AddCascadeMeshletPhase2(RenderGraph& graph, const MeshletShadowContext* meshlet,
		const uint32_t cascade, const ShadowCascade& cascadeData, const RGTextureHandle shadowDepth,
		CascadeMeshletState& state)
	{
		if (!state.hzb.cur.IsValid())
		{
			return; // occlusion 無効(履歴を import していないフレームは cur を書く義務もない)
		}
		// 今フレームのシャドウ深度(packets + meshlet 相1)から HZB(Max = 標準 Z のタイル最遠)を
		// 履歴 cur へ生成(import した cur は**必ず**書く契約)。
		_cascadeHzbPasses[cascade]->AddPassInto(graph, shadowDepth,
			_settings.resolution, _settings.resolution, state.hzb.cur, state.hzbLevels, SpdReduction::Max);
		if (state.occlusionActive && state.cull.deferredList.IsValid())
		{
			// 相1で退避したクラスタを cur HZB で再判定し、復活分を追記描画する(render-once)。
			MeshletCullViewParams hzb1View{};
			hzb1View.hzb = state.hzb.cur;
			hzb1View.hzbWidth = state.hzbDim;
			hzb1View.hzbHeight = state.hzbDim;
			hzb1View.hzbMipCount = state.hzbLevels;
			hzb1View.occlusionEnabled = true;
			hzb1View.occlusionOrtho = true;
			hzb1View.occlusionMinHzbTexels = meshlet->occlusionMinHzbTexels;
			hzb1View.prevViewProj = cascadeData.viewProj; // hzb1 = 今フレーム空間
			const MeshletDeferredCullOutputs deferredOut{
				meshlet->cullPass->AddDeferredCullPass(graph, *meshlet->scene, state.cull, hzb1View) };
			if (deferredOut.meshDispatchArgs.IsValid())
			{
				meshlet->shadowPass->AddDepthAppendPass(graph, *meshlet->scene, state.cull,
					deferredOut, shadowDepth, cascadeData.viewProj, meshlet->material);
			}
		}
		if (state.prevState != nullptr)
		{
			state.prevState->prevViewProj = cascadeData.viewProj;
			state.prevState->valid = true;
		}
	}

	uint32_t CascadedShadowRenderer::ReceiverGridDimension(const uint32_t resolution) noexcept
	{
		// 散布格子 = シャドウ解像度の 1/4(2 冪)。粗くても Max 縮小では保守側(受光面が太る = カリングが減るだけで欠けない)。
		return (std::max)(64u, std::bit_ceil((std::max)(1u, resolution)) / 4u);
	}

	uint32_t CascadedShadowRenderer::ReceiverDilationRadius(const uint32_t resolution, const uint32_t reachTexels) noexcept
	{
		// 受光点は格子のテクセルのどこにでもあるので、届く先の格子のテクセルは最大 ceil(届く距離 / 格子 1 テクセルの影テクセル数) 隣まで
		// = ceil(届く距離 × 格子の一辺 / 影の実解像度)。影テクスチャは実解像度(2 冪とは限らない)で作るので、切り上げた解像度で割らない
		// (Codex 実装レビュー 3 巡目: 1025 で 2 になる = 3 が要る)。
		const uint64_t dim{ ReceiverGridDimension(resolution) };
		const uint64_t res{ (std::max)(1u, resolution) };
		return static_cast<uint32_t>((uint64_t{ reachTexels } * dim + res - 1) / res);
	}

	CascadedShadowRenderer::ReceiverHzbSet CascadedShadowRenderer::AddReceiverHzbPasses(
		RenderGraph& graph, const MeshletShadowContext& meshlet, const uint32_t cascadeCount,
		const Matrix44f* cascadeViewProj, const RGBufferHandle cascadeFit, const float sliceNearPlane)
	{
		ReceiverHzbSet set{};
		const bool fitMode{ cascadeFit.IsValid() };
		if (cascadeCount == 0 || !meshlet.sceneDepth.IsValid() || meshlet.sceneWidth == 0 || meshlet.sceneHeight == 0
			|| (!fitMode && cascadeViewProj == nullptr))
		{
			return set;
		}
		const uint32_t count{ (std::min)(cascadeCount, ShadowOutput::kCascadeCount) };
		// 散布格子 = シャドウ解像度の 1/4(2 冪)。粗くても Max 縮小では保守側(受光面が太る =
		// カリングが減るだけで欠けない)。HZB mip0 はさらに半分(HzbPass の契約)。
		const uint32_t receiverDim{ ReceiverGridDimension(_settings.resolution) };
		set.hzbDim = HzbPass::HalfDimension(receiverDim);
		set.hzbLevels = HzbPass::ComputeLevelCount(receiverDim, receiverDim);
		const uint32_t receiverDilation{ ReceiverDilationRadius(_settings.resolution, meshlet.receiverReachTexels) };

		// カスケード別: 散布先(uint)+ SPD ソース(float)+ HZB ピラミッド。
		RGTextureHandle uintTex[ShadowOutput::kCascadeCount]{};
		RGTextureHandle floatTex[ShadowOutput::kCascadeCount]{};
		for (uint32_t c{ 0 }; c < count; ++c)
		{
			rhi::TextureDesc uintDesc{};
			uintDesc.width = receiverDim;
			uintDesc.height = receiverDim;
			uintDesc.format = rhi::TextureFormat::R32_Uint;
			uintDesc.usage = rhi::TextureUsage::UnorderedAccess;
			uintTex[c] = graph.CreateTexture(u8"ShadowReceiverScatter", uintDesc);

			rhi::TextureDesc floatDesc{};
			floatDesc.width = receiverDim;
			floatDesc.height = receiverDim;
			floatDesc.format = rhi::TextureFormat::R32_Float;
			floatDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			floatTex[c] = graph.CreateTexture(u8"ShadowReceiverDepth", floatDesc);

			rhi::TextureDesc hzbDesc{};
			hzbDesc.width = set.hzbDim;
			hzbDesc.height = set.hzbDim;
			hzbDesc.format = rhi::TextureFormat::R32_Float;
			hzbDesc.numMipLevels = static_cast<uint8_t>(set.hzbLevels);
			hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			set.hzb[c] = graph.CreateTexture(u8"ShadowReceiverHzb", hzbDesc);
		}

		// 再投影行列(カスケード clip ← メイン NDC+depth)を CPU で合成(シェーダは 1 mul)。
		// GPU フィットではカスケード行列が CPU に無い: [0] = invMainViewProj だけ渡し、シェーダがワールドへ戻して
		// フィットバッファのカスケード行列で投影する。
		Matrix44f reproj[ShadowOutput::kCascadeCount]{};
		for (uint32_t c{ 0 }; c < count; ++c)
		{
			reproj[c] = fitMode ? meshlet.invMainViewProj : cascadeViewProj[c] * meshlet.invMainViewProj;
		}

		struct ReceiverPassData
		{
			RGTextureSRV sceneDepth{};
			RGBufferReadAccess cascadeFit{};
			RGTextureUAV uintUav[ShadowOutput::kCascadeCount]{};
			RGTextureUAV floatUav[ShadowOutput::kCascadeCount]{};
		};
		// クリア → 散布 → float 変換を 1 パスずつ(UAV 間は RG がバリアを張る)。
		// 注意: execute ラムダは graph.Execute 時に走る = ローカルへの参照キャプチャ禁止(全部値)。
		const auto fillCommon = [sceneW = meshlet.sceneWidth, sceneH = meshlet.sceneHeight, receiverDim](
			shadowgen::gShadowReceiverCB& constants,
			const RenderGraphRegistry& registry, const ReceiverPassData& data, const uint32_t cascades)
		{
			constants.sceneWidth = sceneW;
			constants.sceneHeight = sceneH;
			constants.receiverDim = receiverDim;
			constants.cascadeCount = cascades;
			constants.cascadeFitSrv = 0xFFFFFFFFu; // 0 は有効な index = 明示的に無効(散布パスだけがフィットで上書き)
			for (uint32_t c{ 0 }; c < cascades; ++c)
			{
				constants.receiverUavs[c] = registry.GetUavIndex(data.uintUav[c]);
			}
		};

		// ---- 深度に無い受光面の印(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。散布と同じ格子へ散布の前に印す。
		//      印のラスタはグラフィックス専用なので、印があるときはクリアと印をグラフィックスキューに置く(async の散布は
		//      印の後で 1 回待つ)。印が無いときは従来どおり(クリアも呼び出し側の async のまま)。 ----
		const bool markPackets{ !meshlet.forwardReceivers.empty() };
		const bool markBounds{ !meshlet.receiverBounds.empty() };
		std::optional<RenderGraph::AsyncComputeScope> markOnGraphics{};
		if (markPackets || markBounds)
		{
			markOnGraphics.emplace(graph, false);
		}

		graph.AddComputePass<ReceiverPassData>(u8"ShadowReceiverClear",
			[&](ComputePassBuilder& builder, ReceiverPassData& data)
			{
				for (uint32_t c{ 0 }; c < count; ++c)
				{
					data.uintUav[c] = builder.Write(graph.CreateUAV(uintTex[c]));
				}
			},
			[device = &_device, pipeline = _receiverClearPipeline, receiverDim, count, fillCommon](
				const RenderGraphRegistry& registry, const ReceiverPassData& data, rhi::CommandContext& ctx)
			{
				shadowgen::gShadowReceiverCB constants{};
				fillCommon(constants, registry, data, count);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((receiverDim + 7) / 8, (receiverDim + 7) / 8, count);
			});

		// 印の定数: CPU フィット = reprojMatrix[c] にカスケードの viewProj(ワールド → カスケード clip)/ GPU フィット = フィットバッファ。
		Matrix44f markMatrix[ShadowOutput::kCascadeCount]{};
		for (uint32_t c{ 0 }; c < count; ++c)
		{
			markMatrix[c] = fitMode ? Matrix44f::Identity : cascadeViewProj[c];
		}
		if (markPackets)
		{
			// 半透明・水面: 主ビューでラスタ(シーン深度に read-only でテスト = 不透明に隠れた画素は印さない)。洗い済み packet(PSO 無効)は
			// sortKey の頂点の経路で共有 PSO を選び、WPO のマテリアルの packet は自分の印の PSO を運ぶ。b1 = packet が運ぶ主ビュー、
			// b0 = packet の push 定数、b2 = 印の定数。
			struct MarkPassData
			{
				RGBufferReadAccess cascadeFit{};
				RGTextureUAV uintUav[ShadowOutput::kCascadeCount]{};
			};
			graph.AddRasterPass<MarkPassData>(u8"ShadowReceiverMarkForward",
				[&](RasterPassBuilder& builder, MarkPassData& data)
				{
					(void)builder.UseDepthTarget(graph.CreateDSV(meshlet.sceneDepth), rhi::DepthStencilTargetAction::Load_Store,
						0.0f, /*readOnly=*/true);
					if (fitMode)
					{
						data.cascadeFit = builder.Read(cascadeFit, rhi::PipelineAccess::SrvPixel); // フィット CS → 印の依存
					}
					for (uint32_t c{ 0 }; c < count; ++c)
					{
						data.uintUav[c] = builder.ReadWrite(graph.CreateUAV(uintTex[c]));
					}
				},
				[device = &_device, meshPipeline = _receiverMarkMeshPipeline, displacedPipeline = _receiverMarkWaterDisplacedPipeline,
					packets = meshlet.forwardReceivers, receiverDim, count,
					m0 = markMatrix[0], m1 = markMatrix[1], m2 = markMatrix[2], m3 = markMatrix[3]](
					const RenderGraphRegistry& registry, const MarkPassData& data, rhi::CommandContext& ctx)
				{
					shadowgen::gShadowReceiverCB constants{};
					constants.receiverDim = receiverDim;
					constants.cascadeCount = count;
					constants.cascadeFitSrv = data.cascadeFit.IsValid() ? registry.GetSrvIndex(data.cascadeFit) : 0xFFFFFFFFu;
					constants.reprojMatrix[0] = m0;
					constants.reprojMatrix[1] = m1;
					constants.reprojMatrix[2] = m2;
					constants.reprojMatrix[3] = m3;
					for (uint32_t c{ 0 }; c < count; ++c)
					{
						constants.receiverUavs[c] = registry.GetUavIndex(data.uintUav[c]);
					}
					// b2 はルート CBV = PSO の差し替え(同じルートシグネチャ)を跨いで保持される。
					ctx.SetPipeline(meshPipeline);
					UploadPassConstants(*device, ctx, constants);
					rhi::PipelineHandle current{ meshPipeline };
					for (const DrawPacket& packet : packets)
					{
						if (packet.state.pipeline.IsValid())
						{
							// WPO のマテリアル: packet が運ぶ印の PSO(cook 産の VS + 印の PS)を Execute が設定する。
							packet.Execute(ctx);
							current = rhi::PipelineHandle{}; // 次の洗い済み packet で共有 PSO を設定し直す
							continue;
						}
						const rhi::PipelineHandle wanted{ packet.sortKey == ShadowReceiverPacketKind::WaterDisplaced
							? displacedPipeline : meshPipeline };
						if (wanted != current)
						{
							ctx.SetPipeline(wanted);
							current = wanted;
						}
						packet.Execute(ctx); // 洗い済み(PSO 無効)= 上の PSO のまま、b1・push・index を設定して描く
					}
				});
		}
		if (markBounds)
		{
			// 粒・髪: 世界の境界箱 1 つにつき 1 dispatch(x = カスケード)。箱の矩形を箱の最遠 z で印す(保守的)。
			graph.AddComputePass<ReceiverPassData>(u8"ShadowReceiverMarkBounds",
				[&](ComputePassBuilder& builder, ReceiverPassData& data)
				{
					if (fitMode)
					{
						data.cascadeFit = builder.Read(cascadeFit, rhi::PipelineAccess::SrvCompute);
					}
					for (uint32_t c{ 0 }; c < count; ++c)
					{
						data.uintUav[c] = builder.ReadWrite(graph.CreateUAV(uintTex[c]));
					}
				},
				[device = &_device, pipeline = _receiverMarkBoundsPipeline, bounds = meshlet.receiverBounds, count, fillCommon,
					m0 = markMatrix[0], m1 = markMatrix[1], m2 = markMatrix[2], m3 = markMatrix[3]](
					const RenderGraphRegistry& registry, const ReceiverPassData& data, rhi::CommandContext& ctx)
				{
					shadowgen::gShadowReceiverCB constants{};
					fillCommon(constants, registry, data, count);
					constants.cascadeFitSrv = data.cascadeFit.IsValid() ? registry.GetSrvIndex(data.cascadeFit) : 0xFFFFFFFFu;
					constants.reprojMatrix[0] = m0;
					constants.reprojMatrix[1] = m1;
					constants.reprojMatrix[2] = m2;
					constants.reprojMatrix[3] = m3;
					ctx.SetPipeline(pipeline);
					for (const BoxSphereBounds& box : bounds)
					{
						const Vector3f boxMin{ box.center - box.boxHalfExtent };
						const Vector3f boxMax{ box.center + box.boxHalfExtent };
						constants.markBoundsMin = Vector4f{ boxMin.GetX(), boxMin.GetY(), boxMin.GetZ(), 0.0f };
						constants.markBoundsMax = Vector4f{ boxMax.GetX(), boxMax.GetY(), boxMax.GetZ(), 0.0f };
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(count, 1, 1);
					}
				});
		}
		markOnGraphics.reset(); // 以降(散布・変換・SPD)は呼び出し側の async 設定に戻す

		graph.AddComputePass<ReceiverPassData>(u8"ShadowReceiverScatter",
			[&](ComputePassBuilder& builder, ReceiverPassData& data)
			{
				data.sceneDepth = builder.Read(graph.CreateSRV(meshlet.sceneDepth), rhi::PipelineAccess::SrvCompute);
				if (fitMode)
				{
					data.cascadeFit = builder.Read(cascadeFit, rhi::PipelineAccess::SrvCompute); // フィット CS → 散布の依存
				}
				for (uint32_t c{ 0 }; c < count; ++c)
				{
					data.uintUav[c] = builder.ReadWrite(graph.CreateUAV(uintTex[c]));
				}
			},
			[device = &_device, pipeline = _receiverScatterPipeline, count, fillCommon, sliceNearPlane,
				sceneW = meshlet.sceneWidth, sceneH = meshlet.sceneHeight,
				m0 = reproj[0], m1 = reproj[1], m2 = reproj[2], m3 = reproj[3]](
				const RenderGraphRegistry& registry, const ReceiverPassData& data, rhi::CommandContext& ctx)
			{
				shadowgen::gShadowReceiverCB constants{};
				fillCommon(constants, registry, data, count);
				constants.reprojMatrix[0] = m0;
				constants.reprojMatrix[1] = m1;
				constants.reprojMatrix[2] = m2;
				constants.reprojMatrix[3] = m3;
				constants.sceneDepthSrv = registry.GetSrvIndex(data.sceneDepth);
				if (data.cascadeFit.IsValid())
				{
					constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit);
					constants.sliceNearPlane = sliceNearPlane; // フィットバッファの分割距離で受光面のスライスを決める(0 = 従来。符号 = 範囲)
				}
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((sceneW + 7) / 8, (sceneH + 7) / 8, 1);
			});

		graph.AddComputePass<ReceiverPassData>(u8"ShadowReceiverConvert",
			[&](ComputePassBuilder& builder, ReceiverPassData& data)
			{
				for (uint32_t c{ 0 }; c < count; ++c)
				{
					data.uintUav[c] = builder.ReadWrite(graph.CreateUAV(uintTex[c]));
					data.floatUav[c] = builder.Write(graph.CreateUAV(floatTex[c]));
				}
			},
			[device = &_device, pipeline = _receiverConvertPipeline, receiverDim, count, fillCommon, receiverDilation](
				const RenderGraphRegistry& registry, const ReceiverPassData& data, rhi::CommandContext& ctx)
			{
				shadowgen::gShadowReceiverCB constants{};
				fillCommon(constants, registry, data, count);
				constants.receiverDilation = receiverDilation;
				for (uint32_t c{ 0 }; c < count; ++c)
				{
					constants.receiverFloatUavs[c] = registry.GetUavIndex(data.floatUav[c]);
				}
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((receiverDim + 7) / 8, (receiverDim + 7) / 8, count);
			});

		// カスケード毎 SPD(Max)。二相 HZB を作らないモードなので _cascadeHzbPasses が空いている。
		for (uint32_t c{ 0 }; c < count; ++c)
		{
			_cascadeHzbPasses[c]->AddPassInto(graph, floatTex[c], receiverDim, receiverDim,
				set.hzb[c], set.hzbLevels, SpdReduction::Max);
		}
		set.valid = true;
		return set;
	}
}
