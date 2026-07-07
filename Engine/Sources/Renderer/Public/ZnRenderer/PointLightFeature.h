#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnCore/Containers/SlotMap.h>
#include <cstdint>

namespace zen
{
	/** PointLightFeature 内の 1 ライトを指す安定ハンドル(index+version)。取得側(WorldRenderBinding)が保持する。 */
	using PointLightHandle = dod::slot_map_key64<GpuPointLight>;

	/**
	* ポイントライトの FeatureProcessor(O3DE の PointLightFeatureProcessor と同型)。
	* **保持型**: レコード(GpuPointLight)を slot_map で所有し、Acquire/Update/Release のハンドル API で
	* 増分更新する。変更時のみ連続配列へ詰め直して自前の GPU バッファ(bindless SRV)へ upload する
	* (毎フレームの再収集/full-replace はしない)。draw packet は出さないので IRenderFeature ではない
	* (ライティングパスが BufferSrv/LightCount を pull して消費する)。
	*/
	class ZNRENDERER_API PointLightFeature final
	{
	public:
		explicit PointLightFeature(rhi::Device& device);

		PointLightFeature(const PointLightFeature&) = delete;
		PointLightFeature& operator=(const PointLightFeature&) = delete;

		/** ライトを登録し、以後の更新/解除に使う安定ハンドルを返す。 */
		[[nodiscard]] PointLightHandle AcquireLight(const GpuPointLight& record);

		/** レコード全体を更新する(色/強度/位置/半径)。無効ハンドルは no-op。 */
		void UpdateLight(PointLightHandle handle, const GpuPointLight& record);

		/** ライトを外す。無効/解放済みハンドルは no-op(冪等)。 */
		void ReleaseLight(PointLightHandle handle);

		/** ライティングパスが pull する GPU 面(バッファ SRV と件数)。 */
		[[nodiscard]] uint32_t BufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t LightCount() const noexcept { return _gpu.Count(); }

		/** GPU バッファ順で index 番目のレコードを返す(シャドウ割当用。順序整合は slot_map 順)。 */
		[[nodiscard]] bool TryGetLight(uint32_t index, GpuPointLight& outLight) const
		{
			uint32_t i{ 0 };
			for (const GpuPointLight& light : _lights)
			{
				if (i++ == index)
				{
					outLight = light;
					return true;
				}
			}
			return false;
		}

	private:
		void Flush(); // 保持レコード → 連続配列 → GPU upload(変更時のみ呼ばれる)

		dod::slot_map<GpuPointLight> _lights{};
		TGpuUploadArray<GpuPointLight> _gpu;
	};
}
