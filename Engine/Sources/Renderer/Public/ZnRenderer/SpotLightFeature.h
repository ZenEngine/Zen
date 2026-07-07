#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnCore/Containers/SlotMap.h>
#include <cstdint>

namespace zen
{
	/** SpotLightFeature 内の 1 ライトを指す安定ハンドル(index+version)。 */
	using SpotLightHandle = dod::slot_map_key64<GpuSpotLight>;

	/**
	* スポットライトの FeatureProcessor(PointLightFeature と同型の保持型)。レコード(GpuSpotLight)を
	* slot_map で所有し、Acquire/Update/Release のハンドル API で増分更新して自前の GPU バッファ
	* (bindless SRV)へ upload する。ライティング/クラスタカリングが BufferSrv/LightCount を pull する。
	*/
	class ZNRENDERER_API SpotLightFeature final
	{
	public:
		explicit SpotLightFeature(rhi::Device& device);

		SpotLightFeature(const SpotLightFeature&) = delete;
		SpotLightFeature& operator=(const SpotLightFeature&) = delete;

		[[nodiscard]] SpotLightHandle AcquireLight(const GpuSpotLight& record);
		void UpdateLight(SpotLightHandle handle, const GpuSpotLight& record);
		void ReleaseLight(SpotLightHandle handle);

		[[nodiscard]] uint32_t BufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t LightCount() const noexcept { return _gpu.Count(); }

		/**
		* GPU バッファ順(=Flush の詰め順)で index 番目のレコードを返す。範囲外は false。
		* シャドウ割当(先頭 N 灯)がシェーダのライト index と一致する根拠は「両者とも slot_map 順」であること。
		*/
		[[nodiscard]] bool TryGetLight(uint32_t index, GpuSpotLight& outLight) const
		{
			uint32_t i{ 0 };
			for (const GpuSpotLight& light : _lights)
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
		void Flush(); // 保持レコード → 連続配列 → GPU upload(変更時のみ)

		dod::slot_map<GpuSpotLight> _lights{};
		TGpuUploadArray<GpuSpotLight> _gpu;
	};
}
