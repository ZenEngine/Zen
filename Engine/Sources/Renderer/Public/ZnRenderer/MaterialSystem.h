#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 共有マテリアルレコードバッファ(bindless `StructuredBuffer<GpuMaterial>` 相当)の所有者。
	* 各レコードに **materialId(= バッファ index)** を割り当て、まとめて GPU バッファへ upload する。
	* 「共有リソースは system/cache が所有」の Material 版(将来 PSO cache と並ぶ)。シェーダは
	* materialId でこのバッファを bindless 引きする([[runtime-material-system]])。
	* device を ctor 注入し dtor でバッファ破棄(**device 破棄より前に破棄すること**)。
	* Upload は **grow-only**: 容量内なら既存バッファへ memcpy、不足時のみ再生成(遅延解放で in-flight は安全)。
	* 再生成で SRV index は変わりうるため、**消費者は index をキャッシュせず BufferSrvIndex() を record 時に
	* 毎フレーム pull すること**(MeshFeature がそうしている。stale index は無効 descriptor → DEVICE_HUNG)。
	* in-place memcpy が安全なのは Register が **append-only** だから(既存レコードは不変=in-flight フレームが
	* 読んでも同一バイト、新レコード領域はまだどの draw も参照しない)。既存レコードの書き換え(live 編集)を
	* 入れるときはフレームごとのバージョニングが必要。
	*/
	class ZNRENDERER_API MaterialSystem final
	{
	public:
		explicit MaterialSystem(rhi::Device& device) : _device{ device } {}
		~MaterialSystem();

		MaterialSystem(const MaterialSystem&) = delete;
		MaterialSystem& operator=(const MaterialSystem&) = delete;

		/** レコードを登録し materialId(index)を返す(CPU 蓄積。GPU 反映は Upload)。 */
		[[nodiscard]] uint32_t Register(const GpuMaterial& record);

		/** 蓄積レコードを GPU バッファへ作成/更新する(Register 後に呼ぶ)。 */
		void Upload();

		/** bindless SRV index(シェーダが materialId で引くバッファ)。未 Upload は InvalidBindlessIndex。 */
		[[nodiscard]] uint32_t BufferSrvIndex() const;

		/**
		* 既定(fallback)マテリアルの materialId。上書きマテリアルを持たない slot はこれで描く。
		* 合成ルート(EngineLoop)が dev/既定マテリアルを Register した際にセットする。
		* 消費者(RenderSceneBinder)は使用時に読む(初期化順序に依存しない)。
		*/
		void SetFallbackMaterialId(uint32_t materialId) noexcept { _fallbackMaterialId = materialId; }
		[[nodiscard]] uint32_t GetFallbackMaterialId() const noexcept { return _fallbackMaterialId; }

	private:
		rhi::Device& _device;
		std::vector<GpuMaterial> _records{};
		rhi::BufferHandle _buffer{};
		size_t _capacityRecords{ 0 }; // 確保済み容量(レコード数)。within なら再生成せず memcpy のみ
		uint32_t _fallbackMaterialId{ 0 }; // 既定マテリアル(未セット時は record 0)
	};
}
