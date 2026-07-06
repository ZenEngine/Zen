#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class ShaderLibrary;

	/** CSM の設定(CVar からは r.Shadow / r.Shadow.Distance のみ。他はコード既定)。 */
	struct ShadowSettings final
	{
		float distance{ 60.0f };        // シャドウが届く最大距離(m)。以遠はライティング側でフェード
		uint32_t resolution{ 2048 };    // カスケード 1 枚の解像度
		float splitLambda{ 0.8f };      // 分割スキームの log/uniform ブレンド(1=log 寄り)
		float slopeScaledDepthBias{ 2.5f };
		int32_t depthBias{ 32 };
		float normalBiasScale{ 1.5f };  // 法線オフセット = カスケードのワールドテクセルサイズ × これ
		float casterMargin{ 30.0f };    // ライト後方へ near を引く距離(視錐台外のキャスターを拾う。パンケーキング併用)
	};

	/** 1 カスケードの出力(ライティングパスへ渡す)。 */
	struct ShadowCascade final
	{
		Matrix44f viewProj{ Matrix44f::Identity }; // world→シャドウ clip(標準 Z: 近=0)
		float texelWorldSize{ 0.0f };              // ワールド空間のテクセルサイズ(法線オフセットバイアス用)
	};

	/** AddPasses の結果。count==0 はシャドウ無し(ライト無し/無効)。 */
	struct ShadowOutput final
	{
		static constexpr uint32_t kCascadeCount{ 4 };
		RGTextureHandle maps[kCascadeCount]{};
		ShadowCascade cascades[kCascadeCount]{};
		uint32_t count{ 0 };
	};

	/**
	* CSM(カスケードシャドウマップ)。太陽(先頭 DirectionalLight)専用。
	*
	* - **安定化フィット**: カスケードはビュー錐台スライスのバウンディングスフィアに合わせ、ライト空間で
	*   テクセルグリッドへスナップする(カメラ回転・移動でシャドウ縁がちらつかない)。
	* - 分割は practical split scheme(log/uniform を splitLambda でブレンド)。
	* - シャドウマップは**標準 Z**(ortho は深度線形で reverse-Z の利得が無く、バイアスを正の慣習に保つ)。
	* - パンケーキング: PSO の depthClipEnable=false で near 手前のキャスターを潰して拾う。
	* - 描画は G-Buffer 用に収集済みの DrawPacket を複製し、PSO(depth-only)と b1(カスケード viewProj)
	*   だけ差し替えて再実行する(ShadowDepth.slang の push 定数レイアウトが MeshGBuffer と一致している前提)。
	*/
	class ShadowPass final
	{
	public:
		ShadowPass(rhi::Device& device, ShaderLibrary& shaders);
		~ShadowPass();

		ShadowPass(const ShadowPass&) = delete;
		ShadowPass& operator=(const ShadowPass&) = delete;

		[[nodiscard]] ShadowSettings& Settings() noexcept { return _settings; }

		/**
		* カスケードを計算し、深度パス群(カスケード毎 1 パス)を graph へ積む。
		* lightDirection = 光の進行方向(正規化不要)。packets = メインビューで収集済みの DrawPacket
		* (graph 所有メモリ)。パケットが空でもカスケード行列は返す(全面 lit になるだけ)。
		*/
		[[nodiscard]] ShadowOutput AddPasses(RenderGraph& graph, const RenderView& mainView,
			const Vector3f& lightDirection, Span<const DrawPacket> packets);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		ShadowSettings _settings{};
	};
}
