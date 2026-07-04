#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnCore/Containers/SlotMap.h>
#include <cstdint>

namespace zen
{
	/** DirectionalLightFeature 内の 1 ライトを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using DirectionalLightHandle = dod::slot_map_key64<GpuDirectionalLight>;

	/**
	* 平行光源の FeatureProcessor(O3DE の DirectionalLightFeatureProcessor と同型)。
	* **保持型**: レコード(GpuDirectionalLight)を slot_map で所有し、Acquire/Update/Release のハンドル API で
	* 増分更新する。変更時のみ連続配列へ詰め直して自前の GPU バッファ(bindless SRV)へ upload する
	* (毎フレームの再収集/full-replace はしない)。draw packet は出さないので IRenderFeature ではない
	* (ライティングパスが BufferSrv/LightCount を pull して消費する)。
	*/
	class ZNRENDERER_API DirectionalLightFeature final
	{
	public:
		explicit DirectionalLightFeature(rhi::Device& device);

		DirectionalLightFeature(const DirectionalLightFeature&) = delete;
		DirectionalLightFeature& operator=(const DirectionalLightFeature&) = delete;

		/** ライトを登録し、以後の更新/解除に使う安定ハンドルを返す。 */
		[[nodiscard]] DirectionalLightHandle AcquireLight(const GpuDirectionalLight& record);

		/** レコード全体を更新する(色/強度/向き)。無効ハンドルは no-op。 */
		void UpdateLight(DirectionalLightHandle handle, const GpuDirectionalLight& record);

		/** ライトを外す。無効/解放済みハンドルは no-op(冪等)。 */
		void ReleaseLight(DirectionalLightHandle handle);

		/** ライティングパスが pull する GPU 面(バッファ SRV と件数)。 */
		[[nodiscard]] uint32_t BufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t LightCount() const noexcept { return _gpu.Count(); }

		/**
		* 最初のライトのレコードを返す(スカイの太陽方向・イルミナンス連動用)。ライトが無ければ false。
		* 複数ある場合は保持順の先頭(=実質最初に登録されたもの)。
		*/
		[[nodiscard]] bool TryGetFirstLight(GpuDirectionalLight& outLight) const;

	private:
		void Flush(); // 保持レコード → 連続配列 → GPU upload(変更時のみ呼ばれる)

		dod::slot_map<GpuDirectionalLight> _lights{};
		TGpuUploadArray<GpuDirectionalLight> _gpu;
	};
}
