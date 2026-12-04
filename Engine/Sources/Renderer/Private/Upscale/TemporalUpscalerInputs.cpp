#include <ZnRenderer/Upscale/TemporalUpscalerInputs.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRhi/Rhi.h>
#include <cmath>
#include <cstring>

namespace zen
{
	bool TemporalUpscalerHistory::Update(const RenderView& view, const uint32_t renderWidth, const uint32_t renderHeight) noexcept
	{
		const bool reset{ _lastFrameIndex == ~0ull || view.GetViewId() != _lastViewId || view.GetFrameIndex() != _lastFrameIndex + 1
			|| renderWidth != _lastWidth || renderHeight != _lastHeight || view.GetTemporalEpoch() != _lastEpoch };
		_lastViewId = view.GetViewId();
		_lastFrameIndex = view.GetFrameIndex();
		_lastWidth = renderWidth;
		_lastHeight = renderHeight;
		_lastEpoch = view.GetTemporalEpoch();
		return reset;
	}

	TemporalUpscalerInputs MakeTemporalUpscalerInputs(RenderFrame& ctx, rhi::Device& device, TemporalUpscalerHistory& history,
		const RGTextureHandle sceneColor, const RGTextureHandle sceneDepth, const RGTextureHandle velocity, const RGTextureHandle reactiveMask)
	{
		const RenderView& view{ ctx.view };
		TemporalUpscalerInputs inputs{};
		inputs.sceneColor = sceneColor;
		inputs.sceneDepth = sceneDepth;
		inputs.velocity = velocity;
		inputs.reactiveMask = reactiveMask;
		inputs.renderWidth = ctx.width;
		inputs.renderHeight = ctx.height;
		inputs.outputWidth = ctx.outputWidth;
		inputs.outputHeight = ctx.outputHeight;
		// view のジッタは NDC(ndc += 2 · px / size)。画面(y 下向き)の「描画内容のずれ」= (px, −py)。
		inputs.jitterPixelX = view.GetJitterX() * static_cast<float>(ctx.width) * 0.5f;
		inputs.jitterPixelY = -(view.GetJitterY() * static_cast<float>(ctx.height) * 0.5f);
		inputs.resetHistory = history.Update(view, ctx.width, ctx.height);

		float m[16];
		std::memcpy(m, &view.GetViewToClip(), sizeof(m));
		inputs.orthographic = m[11] == 0.0f; // 透視は w' = −z(列 2 の w 行 = −1)
		inputs.nearPlane = view.GetNearPlane();
		inputs.verticalFovRadians = (!inputs.orthographic && m[5] != 0.0f) ? 2.0f * std::atan(1.0f / m[5]) : 0.0f;

		// 露出: GBuffer(マテリアルの Exposure ノード)と同じ判定 = 前フレームの確定値。Manual の view・カメラカットは設定値。
		const ExposureParams& exposureSettings{ PostProcessOf(view).Get<ExposureParams>() };
		const bool useState{ exposureSettings.mode != ExposureMode::Manual
			&& ctx.state.AutoExposureStateUsableFor(view.GetTemporalEpoch()) && ctx.state.autoExposure.exposure.IsValid() };
		inputs.exposureStateSrvPlusOne = useState ? device.GetSrvIndex(ctx.state.autoExposure.exposure) + 1u : 0u;
		inputs.manualExposure = exposureSettings.ManualExposure();
		return inputs;
	}
}
