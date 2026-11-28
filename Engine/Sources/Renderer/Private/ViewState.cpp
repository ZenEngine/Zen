#include <ZnRenderer/ViewState.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	// steadyAccess は各パスの消費形態に一致させる(旧: パス内メンバの初期化子と同値)。
	ViewState::ViewState(rhi::Device& device)
		: taaHistory{ device, u8"TaaHistory" }
		, taaAccumulationHistory{ device, u8"TaaAccumulationHistory", rhi::PipelineAccess::SrvCompute }
		, cloudsHistory{ device, u8"CloudHistory", rhi::PipelineAccess::SrvPixel }
		, cloudsDistanceHistory{ device, u8"CloudDistanceHistory", rhi::PipelineAccess::SrvCompute }
		, historyDebugHistory{ device, u8"HistoryDebug", rhi::PipelineAccess::SrvPixel }
		, ssrColorHistory{ device, u8"SsrColorHistory", rhi::PipelineAccess::SrvCompute }
		, ssrHistory{ device, u8"SsrHistory", rhi::PipelineAccess::SrvCompute }
		, ssrMomentsHistory{ device, u8"SsrMomentsHistory", rhi::PipelineAccess::SrvCompute }
		, ssrSurfaceHistory{ device, u8"SsrSurfaceHistory", rhi::PipelineAccess::SrvCompute }
		, ssrDepthHistory{ device, u8"SsrDepthHistory", rhi::PipelineAccess::SrvCompute }
		, reflectionsHistory{ device, u8"ReflectionsHistory", rhi::PipelineAccess::SrvCompute }
		, visBufferHzbHistory{ device, u8"VisBufferHzb", rhi::PipelineAccess::SrvCompute }
		, fogHistory{ device, u8"VolumetricFogHistory", rhi::PipelineAccess::SrvCompute }
		, dofFarHistory{ device, u8"DofFarHistory", rhi::PipelineAccess::SrvCompute }
		, dofNearHistory{ device, u8"DofNearHistory", rhi::PipelineAccess::SrvCompute }
		, _device{ device }
	{
	}

	void ViewState::ResetAutoExposureIfEpochChanged(const uint32_t epoch)
	{
		if (autoExposure.epoch == epoch)
		{
			return;
		}
		autoExposure.epoch = epoch;
		// バッファは壊さずフラグだけ立てる(破棄→再確保だと NOT_ZEROED プールから同じ 12B が
		// 返り、捨てたい前シーンの露出を magic ごと読み戻しうる)。消費は AutoExposurePass。
		autoExposure.resetAdaptation = true;
	}

	ViewState::~ViewState()
	{
		// 遅延生成バッファの回収(rhi の遅延解放=フェンス完了待ちに乗るためインフライトでも安全)。
		if (autoExposure.exposure.IsValid()) { _device.DestroyBuffer(autoExposure.exposure); }
		if (occlusionProbe.readback.IsValid()) { _device.DestroyBuffer(occlusionProbe.readback); }
		if (picking.readback.IsValid()) { _device.DestroyBuffer(picking.readback); }
		if (instanceVisibility.readback.IsValid()) { _device.DestroyBuffer(instanceVisibility.readback); }
		if (oceanSceneCopy.color.IsValid()) { _device.DestroyTexture(oceanSceneCopy.color); }
		if (oceanSceneCopy.depth.IsValid()) { _device.DestroyTexture(oceanSceneCopy.depth); }
	}
}
