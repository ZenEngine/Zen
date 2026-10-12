#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class RenderGraph;
	class RenderGraphBuilder;

	/**
	* 1 つの RenderGraph における共有マテリアルバッファの参照(追跡ハンドル + bindless SRV index)。
	* パス構築側は `MaterialSystem::GraphRef(graph)` で取り、builder の setup で
	* `DeclareMaterialBufferRead(builder, ref)` を呼んでから index をシェーダへ渡す。
	* 未登録(バッファ無し)なら handle は無効・srvIndex は InvalidBindlessIndex。
	*/
	struct MaterialBufferRef final
	{
		RGBufferHandle handle{};
		uint32_t srvIndex{ rhi::InvalidBindlessIndex };
		[[nodiscard]] bool IsValid() const noexcept { return handle.IsValid(); }
	};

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
	* **RenderGraph 依存(順序づけ)**: 読み手は bindless index で直読みするが、upload copy(CopyDst)
	* との順序は graph に宣言しないと張られない(未宣言だと CopyDst→SRV 遷移がグラフ末尾のエピローグまで
	* 遅れ、追記したフレームの描画がコピー中のバッファを読む)。契約は TGpuSceneArray と同じ:
	*   - バッファの追跡ハンドルは `TrackedHandle(graph)`(**1 グラフ 1 import**。二重 import は
	*     RenderGraph が検出せず追跡状態が割れるため、グラフ ID で 1 回に抑える)。
	*   - 自前でパスを積む読み手(VisBuffer ラスタ/リゾルブ・パストレーサ・植生ベイク)は setup で
	*     `DeclareMaterialBufferRead(builder, GraphRef(graph))` を呼ぶ(async compute でも wait edge が張られる)。
	*   - draw list 経由の読み手(G-Buffer/影/速度/ピッキング/半透明/水/ワイヤ…= DrawPacket に index を
	*     焼き込み多数のノードが実行する)は個別宣言が現実的でないため、Flush が copy 直後に
	*     **順序づけ専用パス `MaterialUploadPublish`**(Read(kSteadyAccess) + SideEffect)を積み、
	*     同一キュー上で後続の全パスより前に CopyDst→SRV 遷移を確定させる。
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

		/**
		* パラメータブロックを登録し、バッファ内バイトオフセットを返す(CPU 蓄積。GPU 反映は Flush)。
		* 返した空き(ReleaseBlock)に収まれば先にそこを使う(first fit。余りは空きに残す)。再利用はその場の書き換え
		* (UpdateBlock と同じ = 次の Flush が書き換え位置から写す。同一キューでは前フレームの読みより後に並ぶ)。
		*/
		[[nodiscard]] uint32_t RegisterBlock(Span<const std::byte> block);
		/**
		* 使わなくなったブロックを空きへ返す(資産の解放。Docs/Design/WorldPartition.md §15)。呼び出し側の約束: 返すブロックを参照する
		* 描画(結線)が残っていないこと。末尾は縮めない(SRV index と既存のオフセットを変えない)。
		*/
		void ReleaseBlock(uint32_t offset, uint32_t size);
		/** 空きの合計バイト数(試験・統計)。 */
		[[nodiscard]] size_t FreeBytes() const noexcept;

		/** 既定マテリアル(32B GpuMaterial = DefaultMaterialParams)を登録する糖衣。返り値はバイトオフセット。 */
		[[nodiscard]] uint32_t Register(const GpuMaterial& record);
		/**
		* 登録済みブロックを**その場で**書き換える(Dynamic Material Instance の値更新。DynamicMaterialInstance.md)。
		* CPU 正本 `_blob` を上書きし、次の Flush が [書き換え位置, 末尾) をコピーする(append-only の追記分と統合)。
		* 同一キューでは前フレームの読みより後にコピーが並ぶので in-place で安全。範囲外は無視(false)。
		*/
		bool UpdateBlock(uint32_t offset, Span<const std::byte> block);

		/**
		* ブロックの書き換えの版(登録・その場の書き換えのたびに増える。0 = 一度も書かれていない)。
		* ブロックの中身から作る派生物(RT のヒット面の焼き = RtSurfaceBakeCache)が、作り直しの要否を判定する。
		*/
		[[nodiscard]] uint64_t BlockRevision(uint32_t offset) const noexcept
		{
			const auto it{ _blockRevisions.find(offset) };
			return it != _blockRevisions.end() ? it->second : 0;
		}
		/** 直近の Flush の時点の版(これ以下の版の書き換えは GPU のバッファへ写すパスが積まれている)。 */
		[[nodiscard]] uint64_t FlushedRevision() const noexcept { return _flushedRevision; }

		/** CPU 正本の [offset, offset+size) を読む(診断・テスト用。範囲外は空)。 */
		[[nodiscard]] Span<const std::byte> ReadBlock(uint32_t offset, uint32_t size) const noexcept
		{
			if (static_cast<uint64_t>(offset) + size > _blob.size())
			{
				return {};
			}
			return Span<const std::byte>{ _blob.data() + offset, size };
		}

		/**
		* 追記分(成長時は全量)を DEFAULT ヒープバッファへコピーするパスを graph へ積む。
		* 読みパスより前に呼ぶこと。追記ゼロなら何も積まない。
		*/
		void Flush(RenderGraph& graph);

		/** bindless raw SRV index(シェーダが offset で Load するバッファ)。未 Flush は InvalidBindlessIndex。 */
		[[nodiscard]] uint32_t BufferSrvIndex() const;

		/**
		* このグラフでの永続バッファの追跡ハンドル(1 グラフ 1 import)。Flush の copy と読み手の
		* `builder.Read` の両方がこれを使う。バッファ未生成(未 Flush)なら無効ハンドル。
		*/
		[[nodiscard]] RGBufferHandle TrackedHandle(RenderGraph& graph) const;

		/** 追跡ハンドル + SRV index の組(パス構築時に取り、setup で DeclareMaterialBufferRead へ渡す)。 */
		[[nodiscard]] MaterialBufferRef GraphRef(RenderGraph& graph) const
		{
			return MaterialBufferRef{ .handle = TrackedHandle(graph), .srvIndex = BufferSrvIndex() };
		}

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
		std::vector<std::byte> _blob{};    // CPU 正本(追記 + 空きの再利用)
		struct FreeBlock final
		{
			uint32_t offset{ 0 };
			uint32_t size{ 0 }; // 16B 単位
		};
		std::vector<FreeBlock> _freeBlocks{}; // ReleaseBlock で返った枠(RegisterBlock が first fit で使う)
		rhi::BufferHandle _buffer{};       // DEFAULT ヒープ常駐(GpuOnly)
		mutable rhi::PipelineAccess _bufferAccess{ rhi::PipelineAccess::Undefined }; // graph import 用の現在アクセス(TrackedHandle が更新)
		size_t _capacityBytes{ 0 };        // 確保済み容量(bytes)。within なら追記分コピーのみ
		size_t _uploadedBytes{ 0 };        // Flush 済みバイト数(= 次回コピーの開始オフセット)
		size_t _dirtyBegin{ SIZE_MAX };    // UpdateBlock で書き換えた最小オフセット(SIZE_MAX = なし)。Flush でここから末尾までコピー
		Staging _staging[rhi::MaxFramesInFlight]{};
		uint32_t _stagingCursor{ 0 };
		uint32_t _fallbackParamOffset{ 0 }; // 既定マテリアル(未セット時は先頭ブロック)
		std::unordered_map<uint32_t, uint64_t> _blockRevisions{}; // ブロック先頭 → 版(BlockRevision)
		uint64_t _revision{ 0 };        // 最後に配った版
		uint64_t _flushedRevision{ 0 }; // 直近の Flush 時点の _revision
		mutable uint64_t _trackedGraphId{ 0 };   // 0 = 未追跡(RenderGraph::Id は 1 始まり)
		mutable RGBufferHandle _trackedHandle{}; // _trackedGraphId のグラフでのみ有効
	};

	/**
	* 共有マテリアルバッファの読みをパスへ宣言し、シェーダへ渡す SRV index を返す。
	* 宣言するアクセスは常に定常読みマスク(SrvCompute|SrvNonPixel|SrvPixel = import の finalAccess と同じ)。
	* 読み手ごとに部分集合を宣言すると RenderGraph が「宣言どおりの状態」へ毎フレーム遷移して
	* Srv→Srv のグローバルバリアが往復で出るため、マスクは固定にする。例外 = async compute のパス
	* (builder.IsAsyncCompute())は SrvPixel/SrvNonPixel が非互換なので SrvCompute だけを宣言する。
	* ref が無効(バッファ未生成)なら宣言せず InvalidBindlessIndex を返す。
	*/
	ZNRENDERER_API uint32_t DeclareMaterialBufferRead(RenderGraphBuilder& builder, const MaterialBufferRef& ref);
}
