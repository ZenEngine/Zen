#include "CascadedShadowRenderer.h"
#include "MeshletShadowPass.h"
#include "ShadowCascadeFit.h"
#include "ShadowDrawSupport.h"
#include "../HzbPass.h"
#include "../MeshletCullPass.h"
#include "../MeshletScene.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <cmath>
#include <cstring>

// SDSM 深度リダクションのパス定数ミラー。
#include <Passes/DepthReduce.CsDepthReduce.g.h>

namespace zen
{
	namespace shadowgen = generated::targets::windows_dx12;

	CascadedShadowRenderer::CascadedShadowRenderer(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// depth-only PSO。カリング無し(片面ジオメトリのキャスターも拾う)、パンケーキング
		// (depthClipEnable=false)、slope-scaled バイアスはラスタライザで掛ける(標準 Z なので正)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.ShadowDepth", "VsShadowDepth");
		desc.pixelShader = shaders.GetBytecode("Passes.ShadowDepth", "PsShadowDepth");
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
		desc.debugName = u8"ShadowDepthPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);

		// ---- SDSM: 深度 min/max リダクション(CS)と readback リング。 ----
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc csDesc{};
			csDesc.computeShader = shaders.GetBytecode("Passes.DepthReduce", entryPoint);
			csDesc.debugName = debugName;
			return device.CreateComputePipeline(csDesc);
		};
		_reduceInitPipeline = makeComputePipeline("CsDepthReduceInit", u8"SdsmReduceInitPipeline");
		_reducePipeline = makeComputePipeline("CsDepthReduce", u8"SdsmReducePipeline");
		// バッファは view ごとに遅延生成する(GetOrCreateSdsmState。複数ビューでのスロット衝突防止)。

		// メッシュレットシャドウの二相オクルージョン用 HZB 生成(Max 縮小)。カスケード毎に別実体
		// (SpdPass の atomic バッファは同一グラフ内で二重 import できない)。
		for (std::unique_ptr<HzbPass>& hzb : _cascadeHzbPasses)
		{
			hzb = std::make_unique<HzbPass>(device, shaders);
		}
	}

	CascadedShadowRenderer::~CascadedShadowRenderer()
	{
		for (auto& [viewId, state] : _sdsmStates)
		{
			if (state.readback.IsValid()) { _device.DestroyBuffer(state.readback); }
			if (state.minMax.IsValid()) { _device.DestroyBuffer(state.minMax); }
		}
		if (_reducePipeline.IsValid()) { _device.DestroyPipeline(_reducePipeline); }
		if (_reduceInitPipeline.IsValid()) { _device.DestroyPipeline(_reduceInitPipeline); }
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	CascadedShadowRenderer::SdsmViewState& CascadedShadowRenderer::GetOrCreateSdsmState(uint64_t viewId)
	{
		if (const auto it{ _sdsmStates.find(viewId) }; it != _sdsmStates.end())
		{
			return it->second;
		}

		SdsmViewState state{};
		rhi::BufferDesc minMaxDesc{};
		minMaxDesc.sizeInBytes = 8; // uint×2(minBits/maxBits)
		minMaxDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
		minMaxDesc.memory = rhi::MemoryAccess::GpuOnly;
		minMaxDesc.debugName = u8"SdsmDepthMinMax";
		state.minMax = _device.CreateBuffer(minMaxDesc);

		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = 8ull * rhi::MaxFramesInFlight; // フレームリング(スロット=frameIndex % N)
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"SdsmDepthMinMaxReadback";
		state.readback = _device.CreateBuffer(readbackDesc);

		return _sdsmStates.emplace(viewId, state).first->second;
	}

	void CascadedShadowRenderer::AddDepthReducePasses(RenderGraph& graph, RGTextureHandle sceneDepth, const RenderView& view)
	{
		if (!_settings.sdsm)
		{
			return;
		}
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		const uint64_t frameIndex{ view.FrameIndex() };
		SdsmViewState& state{ GetOrCreateSdsmState(view.ViewId()) }; // per-view(衝突・二重 import 防止)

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

	bool CascadedShadowRenderer::TryReadVisibleRange(uint64_t viewId, uint64_t frameIndex, float nearPlane,
		float& outMinDistance, float& outMaxDistance) const
	{
		if (frameIndex < rhi::MaxFramesInFlight)
		{
			return false; // リング一周前は未確定(初期値ゼロ)
		}
		const auto it{ _sdsmStates.find(viewId) };
		if (it == _sdsmStates.end())
		{
			return false; // このビューのリダクションはまだ走っていない
		}
		const void* mapped{ _device.GetMappedAddress(it->second.readback) };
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
		// reverse-Z(無限遠): view 距離 = near / depth。max(depth) = 最近、min(depth) = 最遠。
		outMinDistance = nearPlane / maxDepth;
		outMaxDistance = nearPlane / minDepth;
		return outMinDistance < outMaxDistance;
	}

	ShadowOutput CascadedShadowRenderer::AddPasses(RenderGraph& graph, const RenderView& mainView,
		const Vector3f& lightDirection, Span<const DrawPacket> packets,
		const MeshletShadowContext* meshlet)
	{
		ShadowOutput output{};

		// ---- カメラ基底・near・tanHalf を抽出(純データ化。フィットは ShadowCascadeFit へ委譲)。 ----
		CascadeFitParams fitParams{};
		if (!BuildCascadeFitParams(mainView, lightDirection, fitParams))
		{
			return output; // 射影/near 未設定
		}
		const float nearPlane{ fitParams.nearPlane };
		const float farPlane{ _settings.distance };
		if (farPlane <= nearPlane)
		{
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
			if (TryReadVisibleRange(mainView.ViewId(), mainView.FrameIndex(), nearPlane, visibleMin, visibleMax))
			{
				// ヒステリシス: 拡大(min 減少 / max 増加)は即時(影の欠けは許容しない)、縮小は
				// 10%/frame に制限。カーテン通過などで視界が急変してもカスケードが 1 フレームで跳ばない。
				SdsmViewState& state{ GetOrCreateSdsmState(mainView.ViewId()) };
				if (state.rangeValid)
				{
					visibleMin = std::fmin(visibleMin, state.smoothedMin * 1.10f);
					visibleMax = std::fmax(visibleMax, state.smoothedMax * 0.90f);
				}
				state.smoothedMin = visibleMin;
				state.smoothedMax = visibleMax;
				state.rangeValid = true;

				const float step{ std::log(1.2f) };
				visibleMin = std::exp(std::floor(std::log(std::fmax(visibleMin, nearPlane)) / step) * step);
				visibleMax = std::exp(std::ceil(std::log(std::fmax(visibleMax, visibleMin)) / step) * step);
				rangeNear = std::fmax(visibleMin, nearPlane);
				rangeFar = std::fmin(std::fmax(visibleMax, rangeNear * 1.5f), farPlane);
				if (rangeFar <= rangeNear)
				{
					rangeNear = nearPlane;
					rangeFar = farPlane; // クランプが衝突(極端な近距離のみ等)はフォールバック
				}
			}
		}

		// ---- 分割 + 安定化フィット(純関数へ委譲。分割スキームとスフィア・フィット/テクセルスナップ)。 ----
		const ShadowCascadeFitSettings fitSettings{ _settings.resolution, _settings.splitLambda, _settings.casterMargin };
		const CascadeFitOutput fit{ FitCascades(fitParams, fitSettings, rangeNear, rangeFar) };
		if (fit.count == 0)
		{
			return output; // フィット不能(不正な入力)
		}
		output.nearPlane = nearPlane;
		for (uint32_t i{ 0 }; i < fit.count; ++i)
		{
			output.splits[i] = fit.splits[i]; // シェーダのカスケード選択(ビュー深度 vs 分割距離)用
		}

		for (uint32_t cascade{ 0 }; cascade < fit.count; ++cascade)
		{
			output.cascades[cascade].viewProj = fit.viewProj[cascade];
			output.cascades[cascade].texelWorldSize = fit.texelWorldSize[cascade];

			// ---- メッシュレット GPU 駆動: カスケードのライト空間でカリング(ortho LOD = シャドウテクセル
			//      基準・コーン無効)。ラスタは下の深度パス内で追記する。 ----
			MeshletCullOutputs meshletCull{};
			HistoryTextureHandles shadowHzb{};
			uint16_t shadowHzbLevels{ 0 };
			uint32_t shadowHzbDim{ 0 };
			PrevCascadeState* prevState{ nullptr };
			bool shadowOcclusionActive{ false };
			if (meshlet != nullptr)
			{
				MeshletCullViewParams cullView{};
				BuildMeshletFrustumPlanesStandardZ(output.cascades[cascade].viewProj, cullView.frustumPlanes);
				cullView.orthoLod = true; // 平行投影 = 距離不変の LOD 誤差
				cullView.coneCullEnabled = false; // CullMode::None(片面キャスターを拾う)と整合
				// 誤差[world] × (1/texelWorldSize) = 誤差[シャドウテクセル]。遠いカスケードほどテクセルが
				// 大きい = 粗い LOD が選ばれる(シャドウ解像度に意味のある頂点だけ描く)。
				const float texel{ output.cascades[cascade].texelWorldSize };
				cullView.lodScale = texel > 0.0f ? 1.0f / texel : 0.0f;
				cullView.lodPixelThreshold = meshlet->lodPixelThreshold;
				cullView.clusterLodEnabled = meshlet->clusterLodEnabled;

				// ---- 二相オクルージョン(render-once): 相1 = 前フレームの自カスケード HZB(Max・標準 Z)
				//      でカリングし occluded は退避。相2(下)= 相1深度の HZB で再判定 → 復活を追記描画。
				//      SDSM/テクセルスナップで行列は毎フレーム動く = 前フレーム行列を対で保存して再投影。 ----
				if (meshlet->occlusionEnabled && cascade < ShadowOutput::kCascadeCount)
				{
					const uint64_t key{ mainView.ViewId() * ShadowOutput::kCascadeCount + cascade };
					HistoryTexture& history{ _shadowHzbHistories.try_emplace(key,
						_device, u8"ShadowCascadeHzb", rhi::PipelineAccess::SrvCompute).first->second };
					shadowHzbDim = HzbPass::HalfDimension(_settings.resolution);
					shadowHzbLevels = HzbPass::ComputeLevelCount(_settings.resolution, _settings.resolution);
					rhi::TextureDesc hzbDesc{};
					hzbDesc.width = shadowHzbDim;
					hzbDesc.height = shadowHzbDim;
					hzbDesc.format = rhi::TextureFormat::R32_Float;
					hzbDesc.numMipLevels = static_cast<uint8_t>(shadowHzbLevels);
					hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
					shadowHzb = history.Import(graph, hzbDesc, mainView.FrameIndex());
					prevState = &_prevCascadeStates[key];
					if (shadowHzb.valid && prevState->valid)
					{
						cullView.hzb = shadowHzb.prev;
						cullView.hzbWidth = shadowHzbDim;
						cullView.hzbHeight = shadowHzbDim;
						cullView.hzbMipCount = shadowHzbLevels;
						cullView.occlusionEnabled = true;
						cullView.occlusionOrtho = true; // 標準 Z: Max 縮小 HZB・nearest > farthest 判定
						cullView.occlusionMinHzbTexels = meshlet->occlusionMinHzbTexels;
						cullView.prevViewProj = prevState->prevViewProj;
						cullView.twoPhaseDeferred = true; // occluded は退避(相2で復活 = 影が欠けない)
						shadowOcclusionActive = true;
					}
				}
				meshletCull = meshlet->cullPass->AddPasses(graph, *meshlet->scene, cullView);
			}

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
				u8"ShadowCascade",
				[&](RasterPassBuilder& builder, ShadowPassData& passData)
				{
					passData.depth = builder.UseDepthTarget(graph.CreateDSV(shadowMap), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
					passData.packets = packets;
					if (meshlet != nullptr && meshletCull.capacity > 0)
					{
						passData.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene, meshletCull);
					}
				},
				[pipeline = _pipeline, cascadeViewConstants,
					meshletShadow = meshlet != nullptr ? meshlet->shadowPass : nullptr,
					cascadeViewProj = output.cascades[cascade].viewProj](
					const RenderGraphRegistry& registry, const ShadowPassData& passData, rhi::CommandContext& commandContext)
				{
					commandContext.SetPipeline(pipeline);                    // depth-only PSO(全 packet 共通)
					commandContext.SetViewConstants(cascadeViewConstants);   // b1 = このカスケードのライト viewProj
					for (const DrawPacket& packet : passData.packets)
					{
						packet.Execute(commandContext); // pipeline/viewConstants はクリア済み=上の設定が生きる
					}
					// メッシュレット GPU 駆動の追記(同一パス内 = Load/Store 往復なし。深度 Less で正しく合成)。
					if (meshletShadow != nullptr)
					{
						meshletShadow->ExecuteDepth(registry, passData.meshletDraw, commandContext, cascadeViewProj);
					}
				}) };
			output.maps[cascade] = pass.depth;

			// ---- 二相オクルージョンの後段: 今フレームのシャドウ深度(packets + meshlet 相1)から
			//      HZB(Max)を履歴 cur へ生成(import した cur は**必ず**書く契約)。相1で退避した
			//      クラスタを cur HZB で再判定し、復活分を追記描画する(render-once)。 ----
			if (shadowHzb.cur.IsValid())
			{
				_cascadeHzbPasses[cascade]->AddPassInto(graph, pass.depth,
					_settings.resolution, _settings.resolution, shadowHzb.cur, shadowHzbLevels,
					SpdReduction::Max); // 標準 Z: タイル最遠 = 最大値
				if (shadowOcclusionActive && meshletCull.deferredList.IsValid())
				{
					MeshletCullViewParams hzb1View{};
					hzb1View.hzb = shadowHzb.cur;
					hzb1View.hzbWidth = shadowHzbDim;
					hzb1View.hzbHeight = shadowHzbDim;
					hzb1View.hzbMipCount = shadowHzbLevels;
					hzb1View.occlusionEnabled = true;
					hzb1View.occlusionOrtho = true;
					hzb1View.occlusionMinHzbTexels = meshlet->occlusionMinHzbTexels;
					hzb1View.prevViewProj = output.cascades[cascade].viewProj; // hzb1 = 今フレーム空間
					const MeshletDeferredCullOutputs deferredOut{
						meshlet->cullPass->AddDeferredCullPass(graph, *meshlet->scene, meshletCull, hzb1View) };
					if (deferredOut.meshDispatchArgs.IsValid())
					{
						meshlet->shadowPass->AddDepthAppendPass(graph, *meshlet->scene, meshletCull,
							deferredOut, pass.depth, output.cascades[cascade].viewProj);
					}
				}
				if (prevState != nullptr)
				{
					prevState->prevViewProj = output.cascades[cascade].viewProj;
					prevState->valid = true;
				}
			}
		}

		output.count = fit.count;
		return output;
	}
}
