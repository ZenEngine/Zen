#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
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
	* パラメータブロックに焼き込む **Material Parameter Collection 参照**のパック規約(u32 1 欄。
	* Docs/Design/MaterialParameterCollection.md)。テクスチャ参照(MaterialTextureRef.h)と同じ流儀で、
	* 生成 Slang には現れない = SourceHash/PSO 不変。
	*
	*   bit  0..19 : bindless SRV index(コレクションバッファ。固定容量 = 生成後に変わらない)
	*   bit 20..31 : レジスタ index(float4 単位。最大 4096)
	*
	* 未解決 0xFFFFFFFF はパックせずそのまま流す(シェーダ側 loadCollectionParameter が 0 を返す)。
	*/
	inline constexpr uint32_t kMaterialCollectionSrvBits{ 20 };
	inline constexpr uint32_t kMaterialCollectionSrvMask{ (1u << kMaterialCollectionSrvBits) - 1u };
	inline constexpr uint32_t kMaterialCollectionMaxRegisters{ 1u << (32 - kMaterialCollectionSrvBits) }; // 4096
	[[nodiscard]] constexpr uint32_t PackMaterialCollectionRef(uint32_t srvIndex, uint32_t registerIndex) noexcept
	{
		return (srvIndex & kMaterialCollectionSrvMask) | (registerIndex << kMaterialCollectionSrvBits);
	}
	[[nodiscard]] constexpr uint32_t UnpackMaterialCollectionSrv(uint32_t packed) noexcept
	{
		return packed & kMaterialCollectionSrvMask;
	}
	[[nodiscard]] constexpr uint32_t UnpackMaterialCollectionRegister(uint32_t packed) noexcept
	{
		return packed >> kMaterialCollectionSrvBits;
	}

	/**
	* Material Parameter Collection の値バッファ(float4 レジスタ列・bindless raw SRV)の所有者。
	* MaterialSystem(パラメータブロック)と違い **値は実行時に書き換わる**(スクリプトが SetScalar/SetVector)ので
	* append-only ではなく、CPU の `_registers` が正本・dirty 範囲を Flush が staging 経由でコピーする。
	*
	* **固定容量**(kMaterialCollectionMaxRegisters × 16B = 64KB)で ctor 時に生成し以後再生成しない =
	* SRV index が安定するので、テクスチャ参照と同じくパラメータブロックへ**焼き込める**(消費側の record 時 pull が要らない)。
	* 溢れたら Allocate が失敗(InvalidRegister)し、そのコレクションを参照する材質は未解決(0)で描く。
	*
	* Flush の順序契約は MaterialSystem と同じ: CollectNode::PrepareScene が MaterialSystem::Flush の直後に呼び、
	* copy → 順序づけ専用パス(全読み手より前に CopyDst→SRV 遷移を確定)。ゲームスレッド専用(record は graph)。
	*/
	class ZNRENDERER_API MaterialCollectionBuffer final
	{
	public:
		static constexpr uint32_t kInvalidRegister{ 0xFFFFFFFFu };

		explicit MaterialCollectionBuffer(rhi::Device& device);
		~MaterialCollectionBuffer();
		MaterialCollectionBuffer(const MaterialCollectionBuffer&) = delete;
		MaterialCollectionBuffer& operator=(const MaterialCollectionBuffer&) = delete;

		/** registerCount 個の float4 レジスタを連続で確保する(append-only)。溢れ = kInvalidRegister。 */
		[[nodiscard]] uint32_t Allocate(uint32_t registerCount);
		/** 確保済み範囲へ値を書く(values = float × 4n。範囲外は切り詰め)。GPU 反映は Flush。 */
		void Write(uint32_t baseRegister, Span<const float> values);
		/** dirty 範囲を DEFAULT ヒープバッファへコピーするパスを graph へ積む(dirty 無しなら何もしない)。 */
		void Flush(RenderGraph& graph);
		/** bindless raw SRV index(固定。ctor で生成済み)。 */
		[[nodiscard]] uint32_t SrvIndex() const;
		/**
		* 値が実際に変わった Write の回数(同じ値の書き直しは数えない。単調増加)。影のキャッシュが Masked の静的なキャスターを
		* 描き直す契機(マスクがコレクションを読みうる。Docs/Design/ShadowCache.md §4.1)。
		*/
		[[nodiscard]] uint64_t ValueChangeSerial() const noexcept { return _valueChangeSerial; }
		/** 確保済みレジスタ数(統計/テスト用)。 */
		[[nodiscard]] uint32_t AllocatedRegisters() const noexcept { return _allocated; }
		/** CPU 正本の読み口(テスト/デバッグ用。float × 4 × 確保数)。 */
		[[nodiscard]] Span<const float> Registers() const noexcept
		{
			return Span<const float>{ _registers.data(), static_cast<size_t>(_allocated) * 4 };
		}

	private:
		[[nodiscard]] RGBufferHandle TrackedHandle(RenderGraph& graph) const;

		struct Staging final
		{
			rhi::BufferHandle buffer{};
		};
		rhi::Device& _device;
		std::vector<float> _registers{};   // CPU 正本(容量分を確保・ゼロ初期化)
		rhi::BufferHandle _buffer{};       // DEFAULT ヒープ常駐(固定容量)
		mutable rhi::PipelineAccess _bufferAccess{ rhi::PipelineAccess::Undefined };
		uint32_t _allocated{ 0 };
		uint32_t _dirtyBegin{ 0xFFFFFFFFu }; // dirty レジスタ範囲 [begin, end)。begin > end = なし
		uint32_t _dirtyEnd{ 0 };
		uint64_t _valueChangeSerial{ 0 };
		Staging _staging[rhi::MaxFramesInFlight]{};
		uint32_t _stagingCursor{ 0 };
		mutable uint64_t _trackedGraphId{ 0 };
		mutable RGBufferHandle _trackedHandle{};
	};
}
