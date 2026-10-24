#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	/**
	* 書き込み一度きりの GpuOnly リソースへの**ページアロケータ式**バッチアップローダ。
	* メッシュ VB/IB のような静的データを Default ヒープへ転送する共通サービス
	* (将来: texture upload / BLAS build input / shader table / streaming buffer)。
	*
	* 毎フレーム CPU が書き換える動的データ(MaterialSystem のパラメータブロブ、GpuUploadArray の
	* ライト配列等)は Upload 常駐が正しく、**ここを使ってはならない**(Default 化すると毎フレーム
	* staging コピーが増えるだけ)。GpuUploadArray が「Upload 常駐の動的配列」、本クラスが
	* 「Default 常駐への一括転送」という役割分担。
	*
	* 使い方(フレームライフサイクル):
	*   描画フレームの先頭    : RetireCompleted()  — フェンス完了ページの回収(RenderSystem::BeginRenderFrame が呼ぶ)
	*   ロード中(PostLoad 等) : UploadBuffer(...)   — staging へ memcpy + コピー要求を積む
	*   描画 submit の前      : Flush()             — 全コピーを 1 コンテキスト・1 submit で流す
	* Flush は描画と同じ Graphics キューへ先に submit するため、キューの FIFO 順序が完了を保証する
	* (CPU 同期 = WaitCpu は不要)。
	*
	* **所有(誰がいつ触れるか)**: 内部に排他は無い。利用者は 2 種類いて、触れる位相で分ける:
	*  - 描画側(feature のグラフ構築: Ocean/Terrain のヘッダ等): 描画中(Frozen)。Flush = UiRenderer のグラフ構築後。
	*  - ゲーム側(結線層の Resolve = GPU 実体の生成、binder のスキンヘッダ): **描画が走っていない間だけ**
	*    = 同期点(SyncWindow)か、描画側を止めたバリアの中。Flush = 同期点の末尾(EngineLoop)。
	* ゲーム側が同期点の外(Open)で積む経路は今は単一スレッドなので動くが、sim と描画を重ねる段では描画中の
	* 利用と衝突する。RenderSceneWriteGate::NoteSharedServiceUse が生成箇所でそれを数える(stats.SceneWrites)。
	* 2 インスタンスに分けない理由: feature(Skinning/Terrain)が両方の位相から同じ参照で積むため、分けると
	* 全 feature の結線が二重化する。位相で分ける方が、同期点方式(描画は同期点の間は止まっている)と整合する。
	*
	* ページの状態遷移: Free → Active(書き込み中) → Flush() → InFlight(フェンス待ち)
	*                  → RetireCompleted() → Free(規格外の大型一時ページはここで破棄)。
	*
	* 将来拡張(必要になった時に追加): UploadBufferWithFinalAccess / SetBudget(uint64_t maxBytesPerFrame)。
	* device を ctor 注入し dtor でページを破棄する(**device 破棄より前に破棄すること**)。
	*/
	class ZNRENDERCORE_API GpuUploadManager final
	{
	public:
		explicit GpuUploadManager(rhi::Device& device);
		~GpuUploadManager();

		GpuUploadManager(const GpuUploadManager&) = delete;
		GpuUploadManager& operator=(const GpuUploadManager&) = delete;

		/**
		* Active ページから領域を確保して data を memcpy し、dst へのコピー要求を積む(submit はしない)。
		* dst は CopyDst usage 付きの GpuOnly バッファであること。data が空なら no-op。
		*/
		void UploadBuffer(rhi::BufferHandle dst, uint64_t dstOffsetBytes, Span<const std::byte> data);

		/**
		* テクスチャの 1 サブリソース(mip × slice)へのコピー要求を積む(submit はしない)。
		* data は**密に詰まった**ピクセル行(rowSizeInBytes × numRows。BC 系はブロック行)であること —
		* 256B 行ピッチへの整形はここで行う。dst は CopyDestination usage 付きであること。
		* レイアウト遷移(Undefined → CopyDst → SrvPixel)は Flush がテクスチャ単位で 1 回ずつ積む。
		*/
		void UploadTexture(rhi::TextureHandle dst, uint32_t mipLevel, uint32_t arraySlice, Span<const std::byte> data);

		/**
		* テクスチャの**部分領域**(1 mip × スライス列 × 直方体)へのコピー要求を積む(タイル更新・アトラス
		* 書き込み・配列スライス一括アップロード用)。data は領域の密なピクセル行を「スライス順 → 深度順 →
		* 行順」で並べたもの(= rowSizeInBytes × numRows × depth × sliceCount。BC 系はブロック行)。
		* 256B 行ピッチ/512B スライス間隔への整形はここで行う。
		* @param currentAccess テクスチャの現在のアクセス(Flush が CopyDst への遷移元にする)。既存内容を残す
		*        部分更新では **Undefined を渡さない**こと(Undefined は内容破棄)。Flush 後は SrvPixel へ戻す。
		*/
		void UploadTextureRegion(rhi::TextureHandle dst, const rhi::TextureCopyRegion& region, Span<const std::byte> data,
			rhi::PipelineAccess currentAccess = rhi::PipelineAccess::SrvPixel);

		/**
		* 積まれた全コピーを 1 つの CommandContext に記録して 1 回だけ submit する(空なら no-op)。
		* 末尾にグローバルバリア(CopyDst → バッチ内 finalAccess の和集合)を 1 発。
		* 使用中(Active)ページに SyncPoint を記録して InFlight へ移す。毎フレーム描画前に呼ぶ。
		*/
		void Flush();

		/**
		* dst 宛ての**未 Flush の**テクスチャコピー要求を捨てる(DestroyTexture の直前に呼ぶ)。
		* 同フレームで「積む → 破棄 → Flush」の順になると、Flush が破棄済みハンドルへバリア/コピーを積むため。
		* ステージング領域はページに残る(次の Flush/Retire で通常どおり回収される)。Flush 済みのコピーは
		* RHI の遅延破棄(フェンス)が守るので対象外。
		*/
		void CancelPendingTexture(rhi::TextureHandle dst);

		/** バッファ版(dst 宛ての未 Flush のコピー要求を捨てる。DestroyBuffer の直前に呼ぶ)。 */
		void CancelPendingBuffer(rhi::BufferHandle dst);

		/**
		* InFlight のうちフェンス完了済みページを Free へ返却する(BeginFrame 相当のタイミングで呼ぶ)。
		* ページ規格(kPageSizeBytes)超の一時大型ページはプールへ戻さずここで破棄する。
		* プールのページも、Free のまま kIdleRetiresBeforeRelease 回続いたものは kMinPooledPages 枚を残して破棄する
		* (ロード時に増えたページが以後ずっと Upload ヒープを占有しないように)。
		*/
		void RetireCompleted();

		/** プールに残すページ数の下限と、Free のまま破棄するまでの RetireCompleted 回数(= 描画フレーム数)。 */
		static constexpr uint32_t kMinPooledPages{ 2 };
		static constexpr uint32_t kIdleRetiresBeforeRelease{ 120 };

		/** 生存ページ数(診断・テスト用)。 */
		[[nodiscard]] uint32_t DebugPageCount() const noexcept;

	private:
		enum class PageState : uint8_t
		{
			Free = 0,
			Active,   // 今フレーム書き込み中
			InFlight, // submit 済み・フェンス待ち
		};

		// std::vector 再配置で参照が死なないよう unique_ptr 保持。破棄済みスロットは nullptr にして再利用する。
		struct Page final
		{
			rhi::BufferHandle buffer{};
			uint64_t capacity{ 0 };
			uint64_t used{ 0 };
			rhi::SyncPoint lastUse{};
			PageState state{ PageState::Free };
			bool pooled{ true }; // false = 規格外の一時大型ページ(Retire 時に破棄)
			uint32_t idleRetires{ 0 }; // Free のまま続いた RetireCompleted 回数
		};

		struct PendingCopy final
		{
			uint32_t pageIndex{ 0 };
			uint64_t stagingOffset{ 0 };
			rhi::BufferHandle dst{};
			uint64_t dstOffset{ 0 };
			uint64_t size{ 0 };
			rhi::PipelineAccess finalAccess{ rhi::PipelineAccess::Undefined }; // Flush で和集合にしてバリア 1 発
		};

		/** テクスチャコピー要求。全域アップロード(UploadTexture)も「mip × 1 スライス全域」の領域として同じ形で持つ。 */
		struct PendingTextureCopy final
		{
			uint32_t pageIndex{ 0 };
			uint64_t stagingOffset{ 0 }; // 512B(placement)アライン済み
			rhi::TextureHandle dst{};
			rhi::TextureCopyRegion region{};
			/** Flush が CopyDst へ遷移する前のアクセス(全域アップロードは Undefined=内容破棄)。 */
			rhi::PipelineAccess beforeAccess{ rhi::PipelineAccess::Undefined };
		};

		struct StagingAllocation final
		{
			uint32_t pageIndex{ 0 };
			uint64_t offset{ 0 };
			std::byte* cpuAddress{ nullptr };
		};

		/** Active ページ(なければ Free 再利用 or 新規)から size バイトを align 境界で bump 確保する。 */
		[[nodiscard]] StagingAllocation Allocate(uint64_t sizeInBytes, uint64_t alignment);

		static constexpr uint64_t kPageSizeBytes{ 4ull * 1024 * 1024 };
		static constexpr uint64_t kAllocAlignment{ 16 };
		static constexpr uint64_t kTexturePlacementAlignment{ 512 }; // D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT

		rhi::Device& _device;
		std::vector<std::unique_ptr<Page>> _pages;
		std::vector<PendingCopy> _pending;
		std::vector<PendingTextureCopy> _pendingTextures;
	};
}
