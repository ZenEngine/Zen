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
	class RenderGraph;

	/**
	* 共有マテリアルパラメータバッファ(bindless raw SRV)の所有者。
	* マテリアルごとに**可変長のパラメータブロック**(cook が構築したブロブ。レイアウトは生成シェーダの
	* GeneratedMaterialParams と一致)を格納し、**バッファ内バイトオフセット**を割り当てる。
	* シェーダはテンプレート(MeshMaterial.slang)が push 定数の offset で `Load<ParameterType>` する。
	* 既定マテリアル(グラフ無し)のブロックは 32B の GpuMaterial(= DefaultMaterialParams)。
	*
	* GPU 側は **DEFAULT ヒープ常駐**(TGpuSceneArray と同型): CPU の `_blob` が正本で、
	* `Flush(graph)` が staging リング経由の CopyBuffer パスを graph へ積む。
	* Register は **append-only**(既存ブロックは不変)なので、差分 = 前回 Flush 以降の追記分だけを
	* コピーする。成長時のみバッファ再生成+全量コピー(旧バッファは遅延解放で in-flight 安全)。
	* マテリアルのライブ編集/ホットリロードは「新しいブロックを追記して結線オフセットを差し替える」
	* (旧ブロックはセッション中ごみとして残る。エディタ用途では許容)。
	*
	* **Flush は読みパス(G-Buffer/resolve/PT)より前に、フレームの各 graph 構築の先頭で呼ぶこと**
	* (RenderPipeline が呼ぶ)。差分ゼロならパスは積まれない(2 ビュー目以降は自然に no-op)。
	* staging リングは MaxFramesInFlight 本(BeginFrame のフェンスがスロット再利用の完了を保証)。
	*
	* 再生成で SRV index は変わりうるため、**消費者は index をキャッシュせず BufferSrvIndex() を
	* record 時に毎回 pull すること**(MeshFeature がそうしている。stale index は無効 descriptor →
	* DEVICE_HUNG)。device を ctor 注入し dtor でバッファ破棄(**device 破棄より前に破棄すること**)。
	*/
	class ZNRENDERER_API MaterialSystem final
	{
	public:
		explicit MaterialSystem(rhi::Device& device) : _device{ device } {}
		~MaterialSystem();

		MaterialSystem(const MaterialSystem&) = delete;
		MaterialSystem& operator=(const MaterialSystem&) = delete;

		/** パラメータブロックを登録し、バッファ内バイトオフセットを返す(CPU 蓄積。GPU 反映は Flush)。 */
		[[nodiscard]] uint32_t RegisterBlock(Span<const std::byte> block);

		/** 既定マテリアル(32B GpuMaterial = DefaultMaterialParams)を登録する糖衣。返り値はバイトオフセット。 */
		[[nodiscard]] uint32_t Register(const GpuMaterial& record);

		/**
		* 追記分(成長時は全量)を DEFAULT ヒープバッファへコピーするパスを graph へ積む。
		* 読みパスより前に呼ぶこと。追記ゼロなら何も積まない。
		*/
		void Flush(RenderGraph& graph);

		/** bindless raw SRV index(シェーダが offset で Load するバッファ)。未 Flush は InvalidBindlessIndex。 */
		[[nodiscard]] uint32_t BufferSrvIndex() const;

		/**
		* 既定(fallback)マテリアルのパラメータオフセット。上書きマテリアルを持たない slot はこれで描く。
		* 合成ルート(EngineLoop)が dev/既定マテリアルを Register した際にセットする。
		* 消費者(RenderSceneBinder)は使用時に読む(初期化順序に依存しない)。
		*/
		void SetFallbackParamOffset(uint32_t offset) noexcept { _fallbackParamOffset = offset; }
		[[nodiscard]] uint32_t GetFallbackParamOffset() const noexcept { return _fallbackParamOffset; }

	private:
		struct Staging final
		{
			rhi::BufferHandle buffer{};
			size_t capacityBytes{ 0 };
		};

		rhi::Device& _device;
		std::vector<std::byte> _blob{};    // CPU 正本(append-only)
		rhi::BufferHandle _buffer{};       // DEFAULT ヒープ常駐(GpuOnly)
		rhi::PipelineAccess _bufferAccess{ rhi::PipelineAccess::Undefined }; // graph import 用の現在アクセス
		size_t _capacityBytes{ 0 };        // 確保済み容量(bytes)。within なら追記分コピーのみ
		size_t _uploadedBytes{ 0 };        // Flush 済みバイト数(= 次回コピーの開始オフセット)
		Staging _staging[rhi::MaxFramesInFlight]{};
		uint32_t _stagingCursor{ 0 };
		uint32_t _fallbackParamOffset{ 0 }; // 既定マテリアル(未セット時は先頭ブロック)
	};
}
