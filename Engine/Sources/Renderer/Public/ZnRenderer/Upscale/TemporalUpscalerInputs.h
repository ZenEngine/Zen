#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <cstdint>

namespace zen
{
	struct RenderFrame;
	class RenderView;

	/**
	* 外部のテンポラルアップスケーラ(XeSS / DLSS / FSR / ゲーム機ごとの方式)へ渡す 1 フレームの入力(Docs/Design/TemporalAntiAliasing.md §6)。
	* 単位と向きは**この型の契約**で、各プラグインはここから SDK の規約へ写すだけにする(プラグインごとに解釈し直さない)。
	*  - 色: 内部解像度の HDR。線形・露出を掛けていない(露出は exposure* の欄)。
	*  - 深度: 内部解像度のデバイス深度。reverse-Z(近い = 1、無限遠 = 0)。透視は遠平面が無限遠。
	*  - velocity: エンジンの規約のまま(RG16F・UV・prevUv = uv − velocity・静止画素は 0)。SDK が要る「全画素のピクセル単位 MV
	*    (現在 → 前フレーム、prev = cur + mv、ジッタを含まない)」は UpscalerVelocityPass で作る(view 定数の行列で静止画素を埋める)。
	*  - ジッタ: 内部解像度ピクセル・y 下向きの「描画内容のずれ」。画素中心が見ているのは(中心 − ずれ)の位置。
	*    エンジンは NDC で +2·px/W・+2·py/H ずらすので、ずれ = (px, −py)。
	*/
	struct TemporalUpscalerInputs final
	{
		RGTextureHandle sceneColor{};
		RGTextureHandle sceneDepth{};
		RGTextureHandle velocity{};
		RGTextureHandle reactiveMask{};     // 任意(R8・1 = 履歴を使わない)。無効 = 無し
		uint32_t renderWidth{ 0 };
		uint32_t renderHeight{ 0 };
		uint32_t outputWidth{ 0 };
		uint32_t outputHeight{ 0 };
		float jitterPixelX{ 0.0f };
		float jitterPixelY{ 0.0f };
		bool resetHistory{ true };          // 初回 / view の切り替え / フレーム飛び / 内部解像度の変化 / 履歴世代(カメラカット等)の変化
		bool orthographic{ false };
		float nearPlane{ 0.0f };            // m(エンジンの 1 単位 = 1 m)
		float verticalFovRadians{ 0.0f };   // 透視のみ(正射影は 0)
		uint32_t exposureStateSrvPlusOne{ 0 }; // 自動露出の状態バッファ(前フレームの確定値)の SRV + 1。0 = 無し = manualExposure
		float manualExposure{ 1.0f };
	};

	/**
	* 外部アップスケーラの履歴のリセット判定(エンジンの HistoryTexture と同じ条件)。プラグインのアップスケーラが 1 つ持ち、
	* 毎フレーム Update を 1 回呼ぶ。SDK の初期化し直し(出力解像度・品質の変化)の後は Invalidate を呼ぶ。
	*/
	class ZNRENDERER_API TemporalUpscalerHistory final
	{
	public:
		/** 今フレームの view と内部解像度を記録し、履歴を捨てるべきかを返す。 */
		[[nodiscard]] bool Update(const RenderView& view, uint32_t renderWidth, uint32_t renderHeight) noexcept;
		void Invalidate() noexcept { _lastFrameIndex = ~0ull; }

	private:
		uint64_t _lastViewId{ 0 };
		uint64_t _lastFrameIndex{ ~0ull };
		uint32_t _lastWidth{ 0 };
		uint32_t _lastHeight{ 0 };
		uint32_t _lastEpoch{ 0 };
	};

	/**
	* 入力の束を作る。テクスチャは呼び出し側が frame.blackboard から読んで渡す(この関数は blackboard を読まない)。
	* 残りの欄(解像度・ジッタ・リセット・カメラ・露出)は ctx と view から埋める。history.Update はここで 1 回呼ぶ。
	*/
	[[nodiscard]] ZNRENDERER_API TemporalUpscalerInputs MakeTemporalUpscalerInputs(RenderFrame& ctx, rhi::Device& device, TemporalUpscalerHistory& history,
		RGTextureHandle sceneColor, RGTextureHandle sceneDepth, RGTextureHandle velocity, RGTextureHandle reactiveMask = {});
}
