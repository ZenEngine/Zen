#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* 共有マテリアルパラメータバッファ(bindless raw SRV)の所有者。
	* マテリアルごとに**可変長のパラメータブロック**(cook が構築したブロブ。レイアウトは生成シェーダの
	* GeneratedMaterialParams と一致)を格納し、**バッファ内バイトオフセット**を割り当てる。
	* シェーダはテンプレート(MeshMaterial.slang)が push 定数の offset で `Load<ParameterType>` する。
	* 既定マテリアル(グラフ無し)のブロックは 32B の GpuMaterial(= DefaultMaterialParams)。
	*
	* device を ctor 注入し dtor でバッファ破棄(**device 破棄より前に破棄すること**)。
	* Upload は **grow-only**: 容量内なら既存バッファへ memcpy、不足時のみ再生成(遅延解放で in-flight は安全)。
	* 再生成で SRV index は変わりうるため、**消費者は index をキャッシュせず BufferSrvIndex() を record 時に
	* 毎フレーム pull すること**(MeshFeature がそうしている。stale index は無効 descriptor → DEVICE_HUNG)。
	* Register は **append-only**(既存ブロックは不変=in-flight フレームが読んでも同一バイト)。
	* マテリアルのライブ編集/ホットリロードは「新しいブロックを追記して結線オフセットを差し替える」
	* (旧ブロックはセッション中ごみとして残る。エディタ用途では許容)。
	*/
	class ZNRENDERER_API MaterialSystem final
	{
	public:
		explicit MaterialSystem(rhi::Device& device) : _device{ device } {}
		~MaterialSystem();

		MaterialSystem(const MaterialSystem&) = delete;
		MaterialSystem& operator=(const MaterialSystem&) = delete;

		/** パラメータブロックを登録し、バッファ内バイトオフセットを返す(CPU 蓄積。GPU 反映は Upload)。 */
		[[nodiscard]] uint32_t RegisterBlock(Span<const std::byte> block);

		/** 既定マテリアル(32B GpuMaterial = DefaultMaterialParams)を登録する糖衣。返り値はバイトオフセット。 */
		[[nodiscard]] uint32_t Register(const GpuMaterial& record);

		/** 蓄積ブロックを GPU バッファへ作成/更新する(Register 後に呼ぶ)。 */
		void Upload();

		/** bindless raw SRV index(シェーダが offset で Load するバッファ)。未 Upload は InvalidBindlessIndex。 */
		[[nodiscard]] uint32_t BufferSrvIndex() const;

		/**
		* 既定(fallback)マテリアルのパラメータオフセット。上書きマテリアルを持たない slot はこれで描く。
		* 合成ルート(EngineLoop)が dev/既定マテリアルを Register した際にセットする。
		* 消費者(RenderSceneBinder)は使用時に読む(初期化順序に依存しない)。
		*/
		void SetFallbackParamOffset(uint32_t offset) noexcept { _fallbackParamOffset = offset; }
		[[nodiscard]] uint32_t GetFallbackParamOffset() const noexcept { return _fallbackParamOffset; }

	private:
		rhi::Device& _device;
		std::vector<std::byte> _blob{};
		rhi::BufferHandle _buffer{};
		size_t _capacityBytes{ 0 };        // 確保済み容量(bytes)。within なら再生成せず memcpy のみ
		uint32_t _fallbackParamOffset{ 0 }; // 既定マテリアル(未セット時は先頭ブロック)
	};
}
