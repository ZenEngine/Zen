#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* ReflectionProbe(ローカル反射プローブ)の feature。プローブ位置からシーンを 6 面レンダリングした
	* キューブマップを IBL(SH9 + GGX プリフィルタ)へ焼き、ライティングのスカイ IBL を置き換える
	* (MVP: シーンに 1 個・ブレンド無しの置換。影響範囲/多重プローブは後続)。
	*
	* 面レンダリング(G-Buffer + ライティングのミニパイプライン)は RenderPipeline 側の責務
	* (ライティング PSO と scene を知るのはあちら)。本 feature は永続リソースと
	* 「面の書き込み → SH/プリフィルタ」のパス群を提供する。SH/プリフィルタの CS は
	* SkyLightCapture.slang の実装を共用する(パイプラインは本 feature が個別に生成)。
	*
	* IsReadyForSampling は SkyLightFeature と同じ 1 フレーム遅延(import 終端遷移がグラフ末尾のため)。
	*/
	class ZNRENDERER_API ReflectionProbeFeature final
	{
	public:
		// SkyLightFeature と同じ設定(ライティング定数の prefilteredMipCount を共有するため mip 数は一致必須)。
		static constexpr uint32_t kCubemapSize{ 128 };
		static constexpr uint32_t kPrefilteredMipCount{ 6 };

		ReflectionProbeFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~ReflectionProbeFeature();

		ReflectionProbeFeature(const ReflectionProbeFeature&) = delete;
		ReflectionProbeFeature& operator=(const ReflectionProbeFeature&) = delete;

		/** 毎フレーム先頭に呼ぶ(ready の 1 フレーム遅延ラッチ)。 */
		void UpdateReady() noexcept { _readyForSampling = _captured; }

		/**
		* キャプチャ要求を積む(ReflectionProbeComponent の配置/移動時に binder が呼ぶ)。
		* 実際の焼きは次の Render で 1 度だけ実行される(<see cref="ConsumePendingCapture"/>)。
		*/
		void RequestCapture(const Vector3f& position) noexcept
		{
			_pendingCapture = true;
			_pendingCapturePosition = position;
		}

		/** 未処理のキャプチャ要求があるか(RenderPipeline が毎フレーム判定)。 */
		[[nodiscard]] bool HasPendingCapture() const noexcept { return _pendingCapture; }

		/** キャプチャ要求を取り出してフラグを下ろす(要求位置を返す)。 */
		[[nodiscard]] Vector3f ConsumePendingCapture() noexcept
		{
			_pendingCapture = false;
			return _pendingCapturePosition;
		}

		/**
		* プローブを無効化する(ReflectionProbeComponent の削除時に binder が呼ぶ)。
		* 焼いたリソースは残すが consumed 状態を落とし、ライティングはスカイ IBL へフォールバックする。
		*/
		void Clear() noexcept
		{
			_captured = false;
			_readyForSampling = false;
			_pendingCapture = false;
		}

		/** キャプチャ開始: ソースキューブを import して書き込み先ハンドルを返す。 */
		[[nodiscard]] RGTextureHandle BeginCapture(RenderGraph& graph);

		/**
		* 面 1 枚の書き込みパスを積む(lit HDR + 深度 → キューブ面。遠平面はスカイキューブで補完)。
		* 返り値は書き込み後のハンドル(次の面はこれへ Write して WAW をグラフに追跡させる)。
		*/
		[[nodiscard]] RGTextureHandle AddFaceCopyPass(RenderGraph& graph, uint32_t faceIndex,
			RGTextureHandle litColor, RGTextureHandle depth, uint32_t skyCubeSrv, RGTextureHandle sourceCube);

		/** 全面書き込み後に呼ぶ: SH9 + GGX プリフィルタのパス群を積む。 */
		void FinishCapture(RenderGraph& graph, RGTextureHandle sourceCube);

		/** キャプチャ済みか。 */
		[[nodiscard]] bool IsCaptured() const noexcept { return _captured; }

		/** 直近キャプチャのワールド位置(デバッグ球の表示位置)。 */
		void SetLastCapturePosition(const Vector3f& position) noexcept { _lastCapturePosition = position; }
		[[nodiscard]] const Vector3f& LastCapturePosition() const noexcept { return _lastCapturePosition; }

		/** 消費(ライティング)が安全か(キャプチャの翌フレーム以降)。 */
		[[nodiscard]] bool IsReadyForSampling() const noexcept { return _readyForSampling; }

		/** 放射照度 SH9(float4×9)raw バッファの bindless SRV。 */
		[[nodiscard]] uint32_t IrradianceShSrv() const;

		/** GGX プリフィルタ済みキューブマップ(TextureCube)の bindless SRV。 */
		[[nodiscard]] uint32_t PrefilteredCubemapSrv() const;

	private:
		rhi::Device& _device;

		rhi::PipelineHandle _faceCopyPipeline{};
		rhi::PipelineHandle _irradianceShPipeline{};
		rhi::PipelineHandle _prefilterPipeline{};

		rhi::TextureHandle _sourceCubemap{};      // 永続(キャプチャ時に焼き直す)
		rhi::TextureHandle _prefilteredCubemap{}; // 永続(同上)
		rhi::BufferHandle _irradianceSh{};        // 永続(同上)

		rhi::DescriptorIndex _sourceCubemapSrv{ rhi::InvalidBindlessIndex };
		rhi::DescriptorIndex _prefilteredCubemapSrv{ rhi::InvalidBindlessIndex };

		Vector3f _lastCapturePosition{ 0.0f, 0.0f, 0.0f };
		Vector3f _pendingCapturePosition{ 0.0f, 0.0f, 0.0f };
		bool _pendingCapture{ false };
		bool _captured{ false };
		bool _readyForSampling{ false };
	};
}
