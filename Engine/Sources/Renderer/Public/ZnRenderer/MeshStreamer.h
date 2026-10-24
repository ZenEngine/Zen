#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshStreamingPolicy.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <offsetAllocator.hpp>

namespace zen
{
	class RenderGraph;
	struct RenderMeshView;

	/**
	* ページ本体の読み出し元(Docs/Design/MeshStreaming.md §6.5)。RenderIntegration が CAS の範囲読みで実装する。
	* 読み込みは別スレッドで進み、描画側の所有スレッドが TryTake で結果を取る。同じページを二重に Request しない(ストリーマが守る)。
	*/
	class IMeshPageSource
	{
	public:
		virtual ~IMeshPageSource() = default;

		enum class Poll : uint8_t
		{
			Pending,
			Ready,
			Failed,
		};

		virtual void Request(uint32_t page, uint64_t offsetBytes, uint32_t sizeBytes) = 0;
		/** Ready なら out にバイト列を入れて要求を消す。Failed も要求を消す。 */
		[[nodiscard]] virtual Poll TryTake(uint32_t page, std::vector<std::byte>& out) = 0;
		/** 要求を取り消す(読み込み中なら結果を捨てる)。 */
		virtual void Cancel(uint32_t page) = 0;
	};

	/** 登録の識別(番号 + 世代)。GPU の要求にも streamKey として載る(読み戻しの遅れの間の入れ替わりを捨てる)。 */
	struct MeshStreamingHandle final
	{
		uint32_t index{ 0xFFFFFFFFu };
		uint32_t generation{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return index != 0xFFFFFFFFu; }
	};

	/** 登録の結果(StaticMeshRenderResource がインスタンスレコード・レガシー描画・BLAS に使う)。 */
	struct MeshStreamingRegistration final
	{
		MeshStreamingHandle handle{};
		rhi::BufferHandle pool{};
		uint64_t rootOffsetBytes{ 0 }; // プール内の根ブロックの先頭(= 頂点 SRV の先頭)
		uint32_t vertexSrv{ 0xFFFFFFFFu };
		uint32_t meshletSrv{ 0xFFFFFFFFu };
		// 階層カリングの木(根ブロックと同じ割り当ての、根の直後。メッシュレット SRV からの相対バイト。0 = 木なし)。
		uint32_t hierarchyOffsetBytes{ 0 };
	};

	/** ビュー 1 つ分のフィードバック(使用リスト / 要求リスト。カリングが書く一時バッファ)。 */
	struct MeshStreamingFeedback final
	{
		RGBufferHandle useList{};
		RGBufferHandle requestList{};
		uint32_t useCapacity{ 0 };
		uint32_t requestCapacity{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return useList.IsValid() && requestList.IsValid(); }
	};

	/** 読み戻しの 1 件(GPU の使用 / 要求リストと同じ形)。 */
	struct MeshStreamingFeedbackRecord final
	{
		uint32_t streamKey{ 0 };
		uint32_t page{ 0 };
		float priority{ 0.0f };
	};

	struct MeshStreamingStats final
	{
		MeshStreamingPolicy::Stats policy{};
		uint32_t registeredMeshes{ 0 };
		uint32_t registrationFailures{ 0 };
		uint32_t loadFailures{ 0 };
		uint64_t rootBytesUsed{ 0 };
		uint64_t rootBytesCapacity{ 0 };
		uint32_t slotCount{ 0 };
		uint32_t requestOverflows{ 0 };   // 累計(要求リストのあふれたビュー数)
		uint32_t lostFeedbacks{ 0 };      // 累計(読み戻しのリングが足りず捨てたビュー数)
		uint64_t uploadedBytesLastFrame{ 0 };
		uint64_t pageBudgetLastFrame{ 0 };    // 直近の導入の決定でページに使えた量(= 予算 − そのフレームの根)
		uint64_t feedbackFramesProcessed{ 0 };
	};

	/**
	* メッシュのページストリーミングの GPU 側(Docs/Design/MeshStreaming.md §5〜§7)。RenderMeshSystem が所有する。
	*  - ページプール(1 本の GPU バッファ = 根の領域 + 64 KB スロットの列)と、メッシュごとの範囲 SRV 2 本
	*  - ページ状態の表(常駐 / 要求の印)
	*  - ページの導入・追い出しのコピー(RenderGraph のパス = async compute のカリングとも同期する)
	*  - ビューごとの使用リスト / 要求リストと、その読み戻し
	* 方針(依存・追い出し)は MeshStreamingPolicy。スレッド: Register / Unregister は描画が止まっている同期点か描画側、
	* BeginFrame とグラフの構築は描画側(どちらも同じ所有スレッド)。
	*/
	class ZNRENDERER_API MeshStreamer final
	{
	public:
		struct Config final
		{
			uint64_t rootPoolBytes{ 64ull << 20 };
			uint64_t pagePoolBytes{ 256ull << 20 };
			uint32_t pageTableCapacity{ 1u << 20 };
			uint32_t requestCapacity{ 16384 };
			uint32_t evictGraceFrames{ 30 };
			uint32_t wantTimeoutFrames{ 8 };
			uint32_t maxLoadsInFlight{ 64 };
		};

		MeshStreamer(rhi::Device& device, const Config& config);
		~MeshStreamer();
		MeshStreamer(const MeshStreamer&) = delete;
		MeshStreamer& operator=(const MeshStreamer&) = delete;

		/** プールを作れたか(false = ページ化メッシュは登録できない。理由はログに 1 回)。 */
		[[nodiscard]] bool IsAvailable() const noexcept;

		/**
		* ページ化メッシュを登録する(根ブロックを次のフレームのコピーで置き、範囲 SRV を作る)。根の領域・ページ表が足りなければ失敗
		* (outError に理由。メッシュは描かれない = 呼び出し側がログと統計に出す)。
		*/
		[[nodiscard]] bool Register(const RenderMeshView& view, std::shared_ptr<IMeshPageSource> source,
			MeshStreamingRegistration& out, std::string* outError);
		/** 登録を外す(常駐表を 0 にし、SRV・根の領域・スロットは GPU が読み終えるフレームの後に返す)。 */
		void Unregister(MeshStreamingHandle handle);
		/** 根ブロックをプールへ置いて公開したか(BLAS はこれより後のフレームに構築する)。 */
		[[nodiscard]] bool IsRootPublished(MeshStreamingHandle handle) const;

		/**
		* 描画フレームの頭(Device::BeginFrame の後): 読み戻しの回収 → 読み込み。ページの導入 / 追い出しはこのフレームの
		* 最初の AddUploadPasses で決める(同期点で登録された根の量をページの予算から引くため = 根の登録より後)。
		*/
		void BeginFrame();

		/**
		* 読み戻し 1 ビュー分を方針へ渡す(GPU の読み戻しとテストの共通の入口)。streamKey の世代が今の登録と違う記録は捨てる。
		* useOverflowed = 使用リストが容量を超えた(本来起きない)= 使用の印が欠けたので全常駐ページを使ったとみなす。
		* streamerFrame = そのビューを描いたストリーマのフレーム(収束の判定)。
		*/
		void SubmitFeedback(Span<const MeshStreamingFeedbackRecord> used, Span<const MeshStreamingFeedbackRecord> requested,
			bool useOverflowed, bool requestOverflowed, uint64_t streamerFrame);
		/** 登録の streamKey(GPU の記録に載る値。テスト・診断用)。無効なら 0。 */
		[[nodiscard]] uint32_t StreamKeyOf(MeshStreamingHandle handle) const;

		/**
		* グラフの頭で呼ぶ(カリングより前): 今フレームのコピーを積み(フレームの最初のグラフだけ)、公開パスでバリアを確定する(毎グラフ)。
		* 読み手のパスはこの後に PoolHandle / ResidencyHandle の読みを宣言する。同じグラフに何度呼んでも 1 回だけ積む。
		*/
		void AddUploadPasses(RenderGraph& graph);

		/** ビューの最初のカリングの前: 使用リスト / 要求リストを作って件数を 0 にする(要求を出さないなら無効を返す)。 */
		[[nodiscard]] MeshStreamingFeedback BeginFeedback(RenderGraph& graph);
		/** ビューの全カリングの後: 両リストを読み戻しのリングへコピーする。 */
		void EndFeedback(RenderGraph& graph, const MeshStreamingFeedback& feedback);

		/** 追跡ハンドル(1 グラフ 1 import)。カリングが読み(プール・常駐表)/ 書き(要求の印)を宣言する。 */
		[[nodiscard]] RGBufferHandle PoolHandle(RenderGraph& graph) const;
		[[nodiscard]] RGBufferHandle ResidencyHandle(RenderGraph& graph) const;
		[[nodiscard]] RGBufferHandle StampHandle(RenderGraph& graph) const;
		[[nodiscard]] uint32_t ResidencySrv() const noexcept;
		[[nodiscard]] uint32_t StampUav() const noexcept;
		/** 要求の印に使う今フレームの番号(1 以上・単調増加)。 */
		[[nodiscard]] uint32_t FeedbackFrame() const noexcept;
		/** 要求・使用の印を出すか(r.MeshStreaming。0 = 根と常駐しているものだけで描く)。 */
		[[nodiscard]] bool FeedbackEnabled() const noexcept;

		/**
		* 収束したか(MeshStreaming.md §9): 読み込み・導入できる待ちが無く、最後に導入したフレームより後に描いたフレームの読み戻しを回収済みで、
		* 登録メッシュがあるなら読み戻しを 1 回以上回収している。スロット不足で待っているものは収束扱い(統計で分かる)。
		*/
		[[nodiscard]] bool IsSettled() const;
		[[nodiscard]] MeshStreamingStats GetStats() const;

		/** ページのスロット 1 つの大きさ(= kMeshStreamingPageBytes)。 */
		static constexpr uint32_t kSlotBytes{ 64u * 1024u };

		/**
		* 常駐の変化の記録(影のキャッシュの無効化。Docs/Design/ShadowCache.md §4.3): ページの導入・追い出しを積んだ登録の番号
		* (MeshStreamingHandle::index)を 1 件ずつ積む。通し番号は単調(ResidencyChangeSequence)で、消費者は前回の位置から読む。
		* 古い記録は上限を超えると捨てる(false = 読み落とし = 消費者は全部をやり直す)。記録は導入を決めたフレーム(AddUploadPasses)に
		* 積まれ、同じフレームのカリングより前に常駐表のコピーが並ぶ。
		*/
		[[nodiscard]] uint64_t ResidencyChangeSequence() const noexcept { return _residencyLogBase + _residencyLog.size(); }
		[[nodiscard]] bool ReadResidencyChanges(uint64_t fromSequence, Span<const uint32_t>& outEntries) const noexcept
		{
			if (fromSequence < _residencyLogBase || fromSequence > ResidencyChangeSequence())
			{
				outEntries = {};
				return false;
			}
			const size_t offset{ static_cast<size_t>(fromSequence - _residencyLogBase) };
			outEntries = Span<const uint32_t>{ _residencyLog.data() + offset, _residencyLog.size() - offset };
			return true;
		}

	private:
		struct Entry;
		struct CopyOp final
		{
			uint32_t target{ 0 };     // 0 = プール / 1 = 常駐表 / 2 = 要求の印
			uint64_t dstOffset{ 0 };
			uint64_t srcOffset{ 0 };  // _staged の中
			uint64_t size{ 0 };
		};
		struct ReadbackSlot final
		{
			rhi::BufferHandle buffer{};
			uint64_t capacityBytes{ 0 };
			uint64_t deviceFrame{ 0 };  // 提出したデバイスのフレーム
			uint64_t streamerFrame{ 0 }; // 提出したストリーマのフレーム(収束の判定)
			uint32_t useCapacity{ 0 };
			uint32_t requestCapacity{ 0 };
			bool armed{ false };
		};

		void Stage(uint32_t target, uint64_t dstOffset, const void* data, uint64_t size);
		void StageResidency(const Entry& entry, uint32_t page, uint32_t value);
		void ProcessReadbacks();
		void PumpLoads();
		void ApplyInstallsAndEvictions();
		[[nodiscard]] Entry* FindEntry(MeshStreamingHandle handle);
		[[nodiscard]] Entry* FindEntryByStreamKey(uint32_t streamKey);
		void ReleaseDeferred();
		[[nodiscard]] static uint32_t MakeStreamKey(uint32_t index, uint32_t generation) noexcept;

		rhi::Device& _device;
		Config _config{};
		std::unique_ptr<MeshStreamingPolicy> _policy{};
		rhi::BufferHandle _pool{};
		rhi::BufferHandle _residency{};
		rhi::BufferHandle _stamps{};
		rhi::BufferHandle _zeros{}; // 件数のクリアのコピー元(16 B のゼロ)
		uint32_t _stampUav{ 0xFFFFFFFFu };
		uint64_t _pageArenaOffset{ 0 };
		uint32_t _slotCount{ 0 };
		std::unique_ptr<OffsetAllocator::Allocator> _rootAllocator{};
		std::unique_ptr<OffsetAllocator::Allocator> _pageTableAllocator{};
		std::vector<std::unique_ptr<Entry>> _entries{};
		std::vector<uint32_t> _freeEntries{};
		std::vector<uint32_t> _entryOfPolicyMesh{};

		std::vector<std::byte> _staged{};
		std::vector<CopyOp> _copies{};
		std::vector<rhi::BufferHandle> _stagingRing{};
		std::vector<uint64_t> _stagingCapacity{};
		std::vector<uint64_t> _stagingLastFrame{}; // 最後に使ったデバイスのフレーム(GPU が読み終えたら使い回す)

		std::vector<ReadbackSlot> _readbacks{};

		struct DeferredRelease final
		{
			uint64_t deviceFrame{ 0 };
			uint32_t vertexSrv{ 0xFFFFFFFFu };
			uint32_t meshletSrv{ 0xFFFFFFFFu };
			OffsetAllocator::Allocation root{};
			OffsetAllocator::Allocation pageTable{};
		};
		std::vector<DeferredRelease> _deferred{};

		// 追跡(1 グラフ 1 import)。
		uint64_t _uploadGraphId{ 0 }; // AddUploadPasses を積んだグラフ(同じグラフに 2 回積まない)
		mutable uint64_t _trackedGraphId{ 0 };
		mutable RGBufferHandle _poolHandle{};
		mutable RGBufferHandle _residencyHandle{};
		mutable RGBufferHandle _stampHandle{};
		mutable rhi::PipelineAccess _poolAccess{ rhi::PipelineAccess::Undefined };
		mutable rhi::PipelineAccess _residencyAccess{ rhi::PipelineAccess::Undefined };
		mutable rhi::PipelineAccess _stampAccess{ rhi::PipelineAccess::Undefined };

		uint64_t _frame{ 0 };            // BeginFrame ごとに +1(要求の印・収束の判定)
		uint64_t _lastFeedbackBeginFrame{ 0 }; // BeginFeedback を呼んだ最新のフレーム(0 = どのビューも要求を出していない)
		uint64_t _stagedRootBytes{ 0 };  // 次のコピーに積んだ根ブロック(そのフレームのページ導入の予算から引く)
		uint64_t _installsDecidedFrame{ 0 }; // 導入を決めたフレーム(1 フレーム 1 回)
		uint64_t _pageBudgetLastFrame{ 0 };
		uint64_t _lastInstallFrame{ 0 };
		uint64_t _lastFeedbackFrame{ 0 }; // 回収した読み戻しのうち最新のストリーマのフレーム
		uint64_t _uploadedBytesLastFrame{ 0 };
		uint32_t _registrationFailures{ 0 };
		uint32_t _loadFailures{ 0 };
		// 常駐の変化の記録(ResidencyChangeSequence)。
		void LogResidencyChange(uint32_t entryIndex);
		std::vector<uint32_t> _residencyLog{};
		uint64_t _residencyLogBase{ 0 };
		uint32_t _requestOverflows{ 0 };
		uint32_t _lostFeedbacks{ 0 };
		uint64_t _feedbackFramesProcessed{ 0 };
		uint64_t _rootBytesUsed{ 0 };
		bool _lostFeedbackPending{ false };
	};
}
