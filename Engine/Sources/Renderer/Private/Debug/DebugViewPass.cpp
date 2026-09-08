#include "DebugViewPass.h"
#include "../Common/HzbPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/DebugView.PsDebugView.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	DebugViewPass::DebugViewPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// フルスクリーンの可視化 PSO。深度・ブレンド無し(選択バッファ → 表示用 LDR の変換のみ)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.DebugView", "VsDebugView");
		desc.pixelShader = shaders.GetBytecode("Passes.DebugView", "PsDebugView");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"DebugViewPipeline";
		_pipeline = psoCache.GetOrCreate(desc);

		// RT 検証ビュー(RayQuery 入り)。非対応ハードでは PSO 生成が失敗するため対応時のみ作る。
		if (device.SupportsRayTracing())
		{
			desc.pixelShader = shaders.GetBytecode("Passes.DebugView", "PsDebugViewRt");
			desc.debugName = u8"DebugViewRtPipeline";
			_rtPipeline = psoCache.GetOrCreate(desc);
		}
	}

	DebugViewPass::~DebugViewPass()
	{
	}

	RGTextureHandle DebugViewPass::AddPass(RenderGraph& graph, const DebugViewInputs& inputs,
		uint32_t width, uint32_t height, DebugViewMode mode, float exposure, float nearPlane, RenderView& view)
	{
		// RT モードは専用 PSO(RayQuery 入り)。非対応デバイスで RT モードが選ばれたら基本 PSO
		// (未知モード=マゼンタ)へフォールバックして落ちないようにする。
		const bool isRtMode{ mode == DebugViewMode::RtAlbedo || mode == DebugViewMode::RtNormal
			|| mode == DebugViewMode::RtInstance };
		const rhi::PipelineHandle pipeline{ (isRtMode && _rtPipeline.IsValid()) ? _rtPipeline : _pipeline };

		// カメラレイ復元(RT モード)。Meshlet モードは VS 再現用に viewProj そのものも要る。
		const Matrix44f viewProj{ view.ViewProj() };
		const Matrix44f invViewProj{ viewProj.InverseFast() };
		float viewToWorldM[16];
		const Matrix44f viewToWorld{ view.WorldToView().InverseFast() };
		std::memcpy(viewToWorldM, &viewToWorld, sizeof(viewToWorldM));
		const Vector3f cameraPos{ viewToWorldM[12], viewToWorldM[13], viewToWorldM[14] };

		rhi::TextureDesc ldrDesc{};
		ldrDesc.width = width;
		ldrDesc.height = height;
		ldrDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		ldrDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle debugColor{ graph.CreateTexture(u8"DebugViewColor", ldrDesc) };

		struct DebugViewPassData
		{
			RGTextureSRV albedo{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV depth{};
			RGTextureSRV ssao{};
			RGTextureSRV sceneColorHdr{};
			RGBufferReadAccess autoExposure{}; // SceneColorHdr / AmbientSh モード(自動露出時のみ有効)
			RGTextureSRV hzb{};       // Hzb モードのみ有効(未生成なら無効)
			RGTextureSRV visBuffer{}; // Meshlet モードのみ有効(VisBuffer 経路に入っていなければ無効)
			RGBufferReadAccess counters{};    // 同上(S2H オーバーレイの実値)
			RGBufferReadAccess drawArgs{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess occludedFlags{}; // debug 赤塗り(無効 = debug off)
			RGBufferReadAccess slotClass{};     // RasterClass(hybrid 時のみ有効)
			RGBufferReadAccess overdraw{};      // Overdraw(計上時のみ有効)
			RGTextureHandle output{};
		};
		const DebugViewPassData& pass{ graph.AddRasterPass<DebugViewPassData>(
			u8"Passes.DebugView",
			[&](RasterPassBuilder& builder, DebugViewPassData& passData)
			{
				// 選択モードが実際にサンプルする入力だけを Read 宣言する(対応は DebugView.slang の switch)。
				// 読まない入力の上流パス(SSAO/ライティング/スカイ/Bloom 等)は RenderGraph の参照カウント
				// カリングで自動的に消える=デバッグビュー中は表示に寄与しないパスを計算しない。
				const bool needAlbedo{ mode == DebugViewMode::Albedo || mode == DebugViewMode::Unlit };
				const bool needNormal{ mode == DebugViewMode::Normal || mode == DebugViewMode::AmbientSh };
				const bool needRm{ mode == DebugViewMode::Roughness || mode == DebugViewMode::Metallic };
				const bool needDepth{ mode == DebugViewMode::Depth || mode == DebugViewMode::AmbientSh
					|| mode == DebugViewMode::PipelineAttribution || mode == DebugViewMode::Ssao
					|| mode == DebugViewMode::Unlit };
				const bool needSsao{ mode == DebugViewMode::Ssao };
				const bool needScene{ mode == DebugViewMode::SceneColorHdr || mode == DebugViewMode::Unlit };
				if (needAlbedo) { passData.albedo = builder.Read(graph.CreateSRV(inputs.albedo)); }
				if (needNormal) { passData.normal = builder.Read(graph.CreateSRV(inputs.normal)); }
				if (needRm) { passData.rm = builder.Read(graph.CreateSRV(inputs.rm)); }
				if (needDepth) { passData.depth = builder.Read(graph.CreateSRV(inputs.depth)); }
				if (needSsao && inputs.ssao.IsValid()) { passData.ssao = builder.Read(graph.CreateSRV(inputs.ssao)); } // SSAO Off 時は無効
				if (needScene) { passData.sceneColorHdr = builder.Read(graph.CreateSRV(inputs.sceneColorHdr)); }
				// 露出を掛けて表示するモードは自動露出バッファも読む(通常描画=Tonemap と同じ明るさになる)。
				const bool needExposure{ needScene || mode == DebugViewMode::AmbientSh };
				if (needExposure && inputs.autoExposureState.IsValid())
				{
					passData.autoExposure = builder.Read(inputs.autoExposureState, rhi::PipelineAccess::SrvPixel);
				}
				// Hi-Z は Hzb モードでのみ生成される。全 mip の SRV を読む(シェーダが hzbMip で Load する)。
				if (inputs.hzb.IsValid())
				{
					passData.hzb = builder.Read(graph.CreateSRV(inputs.hzb));
				}
				// VisBuffer は Meshlet モードでのみ読む。**これを読むことでラスタパスがカリングされずに残る**
				// (リゾルブ以降は誰も読まないので消える = メッシュレット経路だけを切り出して観測できる)。
				if (mode == DebugViewMode::Meshlet && inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
					// カリング出力そのもの(S2H で画面へ印字)。ラスタが空でも args/可視リストの実値が読める。
					passData.counters = builder.Read(inputs.meshletCounters, rhi::PipelineAccess::SrvPixel);
					passData.drawArgs = builder.Read(inputs.meshletDispatchArgs, rhi::PipelineAccess::SrvPixel);
					passData.visibleList = builder.Read(inputs.meshletVisibleList, rhi::PipelineAccess::SrvPixel);
					if (inputs.meshletOccludedFlags.IsValid())
					{
						passData.occludedFlags = builder.Read(inputs.meshletOccludedFlags, rhi::PipelineAccess::SrvPixel);
					}
				}
				// パイプライン帰属(14)は VisBuffer と深度だけで判定する(メッシュレットのオーバーレイ用バッファは不要)。
				// VisBuffer を読むことでラスタパスがカリングされずに残る(= 帰属の緑が正しく出る)。
				if (mode == DebugViewMode::PipelineAttribution && inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
				}
				// MPH ビュー(15-17): payload → 可視リスト → インスタンス(bindless)で復元する。
				if ((mode == DebugViewMode::TriangleDensity || mode == DebugViewMode::ClusterLod
					|| mode == DebugViewMode::RasterClass) && inputs.visBuffer.IsValid())
				{
					passData.visBuffer = builder.Read(graph.CreateSRV(inputs.visBuffer));
					if (inputs.meshletVisibleList.IsValid())
					{
						passData.visibleList = builder.Read(inputs.meshletVisibleList, rhi::PipelineAccess::SrvPixel);
					}
					if (mode == DebugViewMode::RasterClass && inputs.meshletSlotClass.IsValid())
					{
						passData.slotClass = builder.Read(inputs.meshletSlotClass, rhi::PipelineAccess::SrvPixel);
					}
				}
				// Overdraw(18): ラスタが計上したカウンタバッファ(読むことでラスタパスがカリングされずに残る)。
				if (mode == DebugViewMode::Overdraw && inputs.overdraw.IsValid())
				{
					passData.overdraw = builder.Read(inputs.overdraw, rhi::PipelineAccess::SrvPixel);
				}
				passData.output = builder.UseColorTarget(graph.CreateRTV(debugColor), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline, mode, exposure, nearPlane, invViewProj, viewProj, cameraPos,
				tlasSrv = inputs.tlasSrv, shadeTableSrv = inputs.shadeTableSrv,
				shadeTableOffset = inputs.shadeTableOffset, ambientShSrv = inputs.ambientShSrv,
				hzbMip = inputs.hzbMip, meshletInstancesSrv = inputs.meshletInstancesSrv, width, height](
				const RenderGraphRegistry& registry, const DebugViewPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。DebugView.slang の DebugViewPassConstants の生成ミラー。
				shadergen::gDebugViewConstantsCB constants{};
				constants.mode = static_cast<uint32_t>(mode);
				// 宣言していない入力は 0xFFFFFFFF(未使用)。選択モードが使う index だけが有効になる。
				constants.albedoIndex = passData.albedo.IsValid() ? registry.GetSrvIndex(passData.albedo) : 0xFFFFFFFFu;
				constants.normalIndex = passData.normal.IsValid() ? registry.GetSrvIndex(passData.normal) : 0xFFFFFFFFu;
				constants.rmIndex = passData.rm.IsValid() ? registry.GetSrvIndex(passData.rm) : 0xFFFFFFFFu;
				constants.depthIndex = passData.depth.IsValid() ? registry.GetSrvIndex(passData.depth) : 0xFFFFFFFFu;
				constants.ssaoIndex = passData.ssao.IsValid() ? registry.GetSrvIndex(passData.ssao) : 0xFFFFFFFFu;
				constants.sceneColorIndex = passData.sceneColorHdr.IsValid() ? registry.GetSrvIndex(passData.sceneColorHdr) : 0xFFFFFFFFu;
				constants.exposure = exposure;
				constants.exposureBufferIndex = passData.autoExposure.IsValid() ? registry.GetSrvIndex(passData.autoExposure) : 0xFFFFFFFFu;
				constants.nearPlane = nearPlane;
				constants.tlasIndex = tlasSrv;
				constants.shadeTableIndex = shadeTableSrv;
				constants.shadeTableOffset = shadeTableOffset;
				constants.invViewProj = invViewProj;
				constants.cameraPos = cameraPos;
				constants.ambientShIndex = ambientShSrv;
				constants.hzbIndex = passData.hzb.IsValid() ? registry.GetSrvIndex(passData.hzb) : 0xFFFFFFFFu;
				constants.hzbMip = hzbMip;
				// Hi-Z は 2 冪サイズ(画面全体がその全域へ写っている)。シェーダは uv で引くのでサイズが要る。
				constants.hzbWidth = HzbPass::HalfDimension(width);
				constants.hzbHeight = HzbPass::HalfDimension(height);
				constants.visBufferIndex = passData.visBuffer.IsValid() ? registry.GetSrvIndex(passData.visBuffer) : 0xFFFFFFFFu;
				constants.meshletInstancesIndex = meshletInstancesSrv;
				constants.countersIndex = passData.counters.IsValid() ? registry.GetSrvIndex(passData.counters) : 0xFFFFFFFFu;
				constants.drawArgsIndex = passData.drawArgs.IsValid() ? registry.GetSrvIndex(passData.drawArgs) : 0xFFFFFFFFu;
				constants.visibleListIndex = passData.visibleList.IsValid() ? registry.GetSrvIndex(passData.visibleList) : 0xFFFFFFFFu;
				constants.occludedFlagsIndex = passData.occludedFlags.IsValid() ? registry.GetSrvIndex(passData.occludedFlags) : 0xFFFFFFFFu;
				constants.meshletViewProj = viewProj;
				constants.slotClassIndex = passData.slotClass.IsValid() ? registry.GetSrvIndex(passData.slotClass) : 0xFFFFFFFFu;
				constants.overdrawIndex = passData.overdraw.IsValid() ? registry.GetSrvIndex(passData.overdraw) : 0xFFFFFFFFu;
				constants.screenWidth = width;
				constants.screenHeight = height;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
