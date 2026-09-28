#include "XessUpscalerNode.h"
#include "XessUpscalerSettings.h"

#include <ZnRenderer/Upscale/UpscalerVelocityPass.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderCore/TemporalJitter.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#include <algorithm>
#include <cmath>

#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
	ZEN_THIRD_PARTY_INCLUDES_START
	#include <xess/xess.h>
	#include <xess/xess_d3d12.h>
	ZEN_THIRD_PARTY_INCLUDES_END
#endif

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogXessUpscaler, Info, All);

	struct XessUpscalerNode::Context final
	{
#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
		xess_context_handle_t handle{ nullptr };
#endif
		uint32_t outputWidth{ 0 };
		uint32_t outputHeight{ 0 };
		int32_t quality{ -2 };
		bool initialized{ false };
	};

#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
	namespace
	{
		void XessLogCallback(const char* message, const xess_logging_level_t level)
		{
			const char8_t* const text{ reinterpret_cast<const char8_t*>(message != nullptr ? message : "") };
			switch (level)
			{
			case XESS_LOGGING_LEVEL_ERROR:
				ZEN_LOG(LogXessUpscaler, Error, u8"[XeSS] {Message}", text);
				break;
			case XESS_LOGGING_LEVEL_WARNING:
				ZEN_LOG(LogXessUpscaler, Warning, u8"[XeSS] {Message}", text);
				break;
			default:
				ZEN_LOG(LogXessUpscaler, Info, u8"[XeSS] {Message}", text);
				break;
			}
		}

		[[nodiscard]] xess_quality_settings_t ToXessQuality(const int32_t quality) noexcept
		{
			switch (quality)
			{
			case 0: return XESS_QUALITY_SETTING_AA;
			case 1: return XESS_QUALITY_SETTING_ULTRA_QUALITY_PLUS;
			case 2: return XESS_QUALITY_SETTING_ULTRA_QUALITY;
			case 3: return XESS_QUALITY_SETTING_QUALITY;
			case 4: return XESS_QUALITY_SETTING_BALANCED;
			case 5: return XESS_QUALITY_SETTING_PERFORMANCE;
			case 6: return XESS_QUALITY_SETTING_ULTRA_PERFORMANCE;
			default: return XESS_QUALITY_SETTING_BALANCED; // 内部解像度は r.RenderScale 任せ(動的入力解像度)。品質段階は中庸
			}
		}
	}
#endif

	void XessUpscalerNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// Upscale(AfterPostProcess+100)の前。ポスト(DOF/MB/Bloom)は内部解像度で済ませてから出力解像度へ再構成する
		// (各ポストパスは view.Width() = 内部解像度で確保するため。出力解像度ポストは将来課題)。
		// SceneColor は**内部解像度のまま触らない**。出力解像度の色は UpscaledColor(ハンドル)として渡し、Upscale が
		// OutputColor(色+深度)へまとめる = 解像度の意味は成果名で表す(RenderFrameContextCleanup.md)。
		builder.Phase(RenderPhase::AfterPostProcess, 0).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<VelocityProduct>()
			.Optional<PathTracerStateProduct>()
			.Produces<UpscaledColorProduct>()
			.ProvidesCapability<ITemporalJitterProvider>();
	}

	XessUpscalerNode::XessUpscalerNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_velocityPass = std::make_unique<UpscalerVelocityPass>(context.device, context.shaders, context.psoCache);
	}

	XessUpscalerNode::~XessUpscalerNode()
	{
		DestroyContext();
	}

	void* XessUpscalerNode::QueryCapability(const StringId capability) noexcept
	{
		static const StringId key{ ITemporalJitterProvider::kCapabilityName };
		return capability == key ? static_cast<ITemporalJitterProvider*>(this) : nullptr;
	}

	ITemporalJitterProvider::Result XessUpscalerNode::ResolveTemporalSetup(const Request& request) const noexcept
	{
		Result result{};
		result.renderScale = request.requestedRenderScale;
		if (GCVarXess.Get() == 0 || _failed)
		{
			return result; // Off: ジッタ無し・等倍(r.RenderScale)= Output のバイリニアへ
		}
		// 品質段階からの内部解像度比(< 0 は r.RenderScale に従う)。
		const float ratio{ XessQualityUpscaleRatio(GCVarXessQuality.Get()) };
		if (ratio > 0.0f)
		{
			result.renderScale = std::clamp(1.0f / ratio, 0.25f, 1.0f);
		}
		// 系列長は比に応じて伸ばす(等倍 8 位相 × 面積比。内部 1 ピクセルが覆う出力ピクセル群に標本を行き渡らせる)。
		const TemporalJitterPixels jitter{ HaltonJitterPixels(request.frameIndex, TemporalJitterPhaseCount(result.renderScale)) };
		result.active = true;
		result.pixelX = jitter.x;
		result.pixelY = jitter.y;
		return result;
	}

	void XessUpscalerNode::DestroyContext() noexcept
	{
#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
		if (_context != nullptr && _context->handle != nullptr)
		{
			_device.WaitIdle(); // コンテキストの GPU 資源(履歴/重み)が in-flight のまま消えないように
			(void)xessDestroyContext(_context->handle);
			_context->handle = nullptr;
		}
#endif
		_context.reset();
	}

	bool XessUpscalerNode::EnsureContext(const uint32_t outputWidth, const uint32_t outputHeight, const int32_t quality)
	{
#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
		if (_failed)
		{
			return false;
		}
		if (_context != nullptr && _context->initialized && _context->outputWidth == outputWidth
			&& _context->outputHeight == outputHeight && _context->quality == quality)
		{
			return true;
		}
		if (_context == nullptr)
		{
			_context = std::make_unique<Context>();
			const xess_result_t created{ xessD3D12CreateContext(_device.GetD3D12Device(), &_context->handle) };
			if (created != XESS_RESULT_SUCCESS || _context->handle == nullptr)
			{
				ZEN_LOG(LogXessUpscaler, Error,
					u8"[XeSS] xessD3D12CreateContext に失敗しました(result={Result})。r.XeSS を無効扱いにします(Output のバイリニアへフォールバック)",
					static_cast<int32_t>(created));
				_context.reset();
				_failed = true;
				return false;
			}
			(void)xessSetLoggingCallback(_context->handle, XESS_LOGGING_LEVEL_WARNING, &XessLogCallback);
			if (xessIsOptimalDriver(_context->handle) == XESS_RESULT_WARNING_OLD_DRIVER)
			{
				ZEN_LOG(LogXessUpscaler, Warning, u8"[XeSS] ドライバが古い可能性があります(品質/性能が落ちることがあります)");
			}
		}
		// 出力解像度/品質が変わった: GPU を待ってから Init し直す(内部ストレージは出力解像度依存)。
		if (_context->initialized)
		{
			_device.WaitIdle();
		}
		xess_d3d12_init_params_t initParams{};
		initParams.outputResolution.x = outputWidth;
		initParams.outputResolution.y = outputHeight;
		initParams.qualitySetting = ToXessQuality(quality);
		// 深度は reverse-Z、露出は SDK の自動露出(HDR の非プリエクスポーズ入力)。MV は低解像度・非ジッタ・ピクセル単位(既定)。
		initParams.initFlags = XESS_INIT_FLAG_INVERTED_DEPTH | XESS_INIT_FLAG_ENABLE_AUTOEXPOSURE;
		const xess_result_t inited{ xessD3D12Init(_context->handle, &initParams) };
		if (inited != XESS_RESULT_SUCCESS)
		{
			ZEN_LOG(LogXessUpscaler, Error,
				u8"[XeSS] xessD3D12Init に失敗しました(result={Result} output={W}x{H})。r.XeSS を無効扱いにします",
				static_cast<int32_t>(inited), outputWidth, outputHeight);
			_failed = true;
			DestroyContext();
			return false;
		}
		_context->initialized = true;
		_context->outputWidth = outputWidth;
		_context->outputHeight = outputHeight;
		_context->quality = quality;
		_lastFrameIndex = ~0ull; // 履歴は Init で消える = 次の Execute はリセット
		ZEN_LOG(LogXessUpscaler, Info, u8"[XeSS] 初期化: output={W}x{H} quality={Quality}", outputWidth, outputHeight, quality);
		return true;
#else
		(void)outputWidth; (void)outputHeight; (void)quality;
		if (!_failed)
		{
			ZEN_LOG(LogXessUpscaler, Warning, u8"[XeSS] このビルドには XeSS SDK がリンクされていません(ZEN_WITH_XESS 未定義)");
			_failed = true;
		}
		return false;
#endif
	}

	void XessUpscalerNode::BuildGraph(RenderFrame& ctx)
	{
		_executedLastBuild = false;
		if (GCVarXess.Get() == 0)
		{
			return; // Off: 成果は触らない(内部 != 出力なら Upscale がバイリニアで揃える)
		}
		if (const PathTracerStateProduct::Type* pathTracer{ ctx.TryRead<PathTracerStateProduct>() }; pathTracer != nullptr && pathTracer->active)
		{
			return; // 蓄積が AA を担う(ジッタも止まっている)
		}
		const uint32_t inputWidth{ ctx.width };
		const uint32_t inputHeight{ ctx.height };
		const uint32_t outputWidth{ ctx.outputWidth };
		const uint32_t outputHeight{ ctx.outputHeight };
		if (inputWidth == 0 || inputHeight == 0 || outputWidth == 0 || outputHeight == 0)
		{
			return;
		}
		const int32_t quality{ GCVarXessQuality.Get() };
		if (!EnsureContext(outputWidth, outputHeight, quality))
		{
			return;
		}
#if defined(ZEN_WITH_XESS) && ZEN_WITH_XESS
		RenderGraph& graph{ ctx.graph };
		const RenderView& view{ ctx.view };
		const RGTextureHandle sceneColor{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepth{ ctx.Read<SceneDepthProduct>() };
		const RGTextureHandle velocity{ ctx.Read<VelocityProduct>() };

		// 密なピクセル単位 MV(現在 → 前フレーム)。静的画素はカメラ再投影で埋める。
		const RGTextureHandle denseVelocity{ _velocityPass->AddPass(graph, velocity, sceneDepth, view) };

		// 出力(出力解像度・入力と同じ HDR フォーマット・UAV)。
		rhi::TextureDesc outDesc{};
		outDesc.width = outputWidth;
		outDesc.height = outputHeight;
		outDesc.format = graph.GetTextureDesc(sceneColor).format;
		outDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle output{ graph.CreateTexture(u8"XessUpscaledColor", outDesc) };

		// 履歴リセット: 初回 / view 切替 / 入力解像度変化 / フレーム飛び / **履歴世代(epoch)の変化**。
		// 世代は ViewportContext::InvalidateTemporalHistory(カメラカット・シーン差し替え・ジョブ切替)が進める共通の無効化通知で、
		// エンジン側の履歴(TAA/SSR/露出)と同じ契約に従う = プラグイン固有の状態でも無効化の口は 1 つ(RenderFrameContextCleanup.md §5-3)。
		const bool reset{ _lastFrameIndex == ~0ull || view.ViewId() != _lastViewId || view.FrameIndex() != _lastFrameIndex + 1
			|| inputWidth != _lastInputWidth || inputHeight != _lastInputHeight || view.TemporalEpoch() != _lastEpoch };
		_lastViewId = view.ViewId();
		_lastFrameIndex = view.FrameIndex();
		_lastInputWidth = inputWidth;
		_lastInputHeight = inputHeight;
		_lastEpoch = view.TemporalEpoch();
		_resetLastBuild = reset;

		// ジッタ: view の NDC 値(ndc += 2 * px / size)→ 内部解像度ピクセル。XeSS は [2][1] から減算する規約なので y を反転。
		const float jitterPixelX{ view.JitterX() * static_cast<float>(inputWidth) * 0.5f };
		const float jitterPixelY{ -(view.JitterY() * static_cast<float>(inputHeight) * 0.5f) };

		struct PassData final
		{
			RGTextureSRV color{};
			RGTextureSRV depth{};
			RGTextureSRV velocity{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<PassData>(
			u8"XeSS.Upscale",
			[&](ComputePassBuilder& builder, PassData& passData)
			{
				// 宣言アクセス = SDK が要求する状態(入力 = compute SRV レイアウト、出力 = UAV レイアウト)。
				passData.color = builder.Read(graph.CreateSRV(sceneColor), rhi::PipelineAccess::SrvCompute);
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvCompute);
				passData.velocity = builder.Read(graph.CreateSRV(denseVelocity), rhi::PipelineAccess::SrvCompute);
				passData.output = builder.Write(graph.CreateUAV(output), rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, handle = _context->handle, sceneColor, sceneDepth, denseVelocity, output,
				inputWidth, inputHeight, jitterPixelX, jitterPixelY, reset](
				const RenderGraphRegistry& registry, const PassData&, rhi::CommandContext& commandContext)
			{
				xess_d3d12_execute_params_t params{};
				params.pColorTexture = device->GetD3D12Resource(registry.GetTexture(sceneColor));
				params.pVelocityTexture = device->GetD3D12Resource(registry.GetTexture(denseVelocity));
				params.pDepthTexture = device->GetD3D12Resource(registry.GetTexture(sceneDepth));
				params.pOutputTexture = device->GetD3D12Resource(registry.GetTexture(output));
				params.jitterOffsetX = jitterPixelX;
				params.jitterOffsetY = jitterPixelY;
				params.exposureScale = 1.0f;
				params.resetHistory = reset ? 1u : 0u;
				params.inputWidth = inputWidth;
				params.inputHeight = inputHeight;
				// SDK は自分のヒープ/ルートシグネチャ/PSO を command list へ設定して戻る = 後で張り直す。
				const xess_result_t result{ xessD3D12Execute(handle, commandContext.GetD3D12CommandList(), &params) };
				commandContext.RestoreGlobalBindings();
				if (result != XESS_RESULT_SUCCESS)
				{
					ZEN_LOG(LogXessUpscaler, Error, u8"[XeSS] xessD3D12Execute に失敗しました(result={Result})", static_cast<int32_t>(result));
				}
			});

		ctx.Write<UpscaledColorProduct>(UpscaledColorProduct::Type{ output });
		_executedLastBuild = true;
#endif
	}
}
