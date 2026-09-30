#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Span.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* メッシュのページストリーミングの**方針**(GPU を持たない純粋な状態機械。Docs/Design/MeshStreaming.md §6)。
	* ページの状態(未常駐 / 読み込み中 / 読み込み済み / 常駐 / 失敗)、依存、スロットの割り当て、追い出しを決める。
	* GPU のバッファ・読み込み・アップロードは MeshStreamer が行い、ここへ結果を渡す。単体テストはこのクラスを直接叩く。
	*
	* 約束:
	*  - 常駐は上向きに閉じる: ページは依存がすべて常駐してからでないと常駐にしない(§6.3)。
	*  - 依存されているページ(常駐しているより細かいページがある)は追い出さない。
	*  - 有効な待ち(要る・読み込み中・読み込み済み)のページの依存閉包は、要求の再受信に関係なく追い出さない。
	*    待ちは要求が wantTimeoutFrames 来なければ取り消す。
	*  - 使ってから猶予フレームが経っていないページは追い出さない。候補が無ければ導入を待たせる(入れ替え続けない)。
	*  - 追い出したスロットは delayFrames 後まで再利用しない(前のフレームの GPU がまだ読みうる)。
	*/
	class ZNRENDERER_API MeshStreamingPolicy final
	{
	public:
		struct Config final
		{
			uint32_t slotCount{ 0 };
			uint32_t evictGraceFrames{ 30 };
			uint32_t slotReuseDelayFrames{ 4 };  // MaxFramesInFlight + 1
			uint32_t wantTimeoutFrames{ 8 };     // 要求がこのフレーム数来なければ「もう要らない」
			uint32_t maxLoadsInFlight{ 32 };
		};

		/** メッシュ 1 つのページ表(cook 済み。依存は各ページより前のページ番号)。 */
		struct MeshDesc final
		{
			Span<const uint32_t> pageSizes{};
			Span<const uint32_t> firstDependency{}; // pageSizes と同じ長さ
			Span<const uint32_t> dependencyCount{};
			Span<const uint32_t> dependencies{};
		};

		struct PageRef final
		{
			uint32_t mesh{ 0 };
			uint32_t page{ 0 };
			[[nodiscard]] bool operator==(const PageRef&) const = default;
		};

		struct Install final
		{
			PageRef page{};
			uint32_t slot{ 0 };
		};

		struct Eviction final
		{
			PageRef page{};
			uint32_t slot{ 0 };
		};

		struct Stats final
		{
			uint32_t meshes{ 0 };
			uint32_t residentPages{ 0 };
			uint32_t freeSlots{ 0 };
			uint32_t loading{ 0 };
			uint32_t loadedWaitingDependencies{ 0 };
			uint32_t loadedWaitingSlot{ 0 }; // 依存は揃っているがスロットが無い(不足)
			uint32_t wantedNotLoaded{ 0 };
			uint32_t failedPages{ 0 };
			uint64_t installs{ 0 };
			uint64_t evictions{ 0 };
		};

		explicit MeshStreamingPolicy(const Config& config);

		/** メッシュを足す(返り値 = メッシュ番号。解除後に再利用される)。依存が前のページを指さない表は拒否(UINT32_MAX)。 */
		[[nodiscard]] uint32_t AddMesh(const MeshDesc& desc);
		/**
		* メッシュを外す。常駐していたページのスロットは delay 後に空きへ戻る(戻るまで再利用しない)。
		* 読み込み中の結果は、その後の OnLoaded で捨てられる(メッシュ番号の世代が違う)。
		*/
		void RemoveMesh(uint32_t mesh);

		/** フレームの頭(遅延の過ぎたスロットを空きへ戻す)。 */
		void BeginFrame(uint64_t frame);

		/** 使用リストの 1 件(常駐ページが今フレーム使われた)。 */
		void OnUsed(PageRef page);
		/** 要求リストの 1 件(未常駐ページが目標の切り口にある)。依存閉包も要る / 使う印を付ける。 */
		void OnRequested(PageRef page, float priority);
		/**
		* 読み戻しが欠けたフレーム(リングのスロット不足等)。使用の印が届かなかったので、常駐ページを全部「使った」とみなす
		* (欠けた情報を「使っていない」と読んで追い出さない)。
		*/
		void OnFeedbackLost();

		/** 読み込みを始めてよいページ(優先度の高い順 → ページ番号の小さい順 = 粗い順)。返したページは読み込み中になる。 */
		[[nodiscard]] std::vector<PageRef> TakeLoads();
		/** 読み込みの結果(失敗 = 以後そのページは要求されても読まない)。 */
		void OnLoaded(PageRef page, bool succeeded);
		/** 読み込み中のページを取り消す(もう要らない)。 */
		[[nodiscard]] std::vector<PageRef> TakeCancelledLoads();

		/**
		* 今フレームに導入するページ(依存が揃った読み込み済み。スロットは空きか追い出しで得る)。
		* maxBytes = 1 フレームに送る上限。outEvictions に今フレームの追い出しが入る(常駐表を 0 にする)。
		*/
		[[nodiscard]] std::vector<Install> TakeInstalls(uint64_t maxBytes, std::vector<Eviction>& outEvictions);

		[[nodiscard]] bool IsResident(PageRef page) const;
		[[nodiscard]] bool IsLoaded(PageRef page) const;
		/** 読み込みが終わり、依存も揃い、スロットさえあれば導入できるページがあるか / 読み込み中があるか(収束の判定)。 */
		[[nodiscard]] bool HasPendingWork() const;
		[[nodiscard]] Stats GetStats() const;
		/** ページの最後に使ったフレーム(テスト・診断)。 */
		[[nodiscard]] uint64_t LastUsedFrame(PageRef page) const;

	private:
		enum class State : uint8_t
		{
			Absent,
			Loading,
			Loaded,
			Resident,
			Failed,
		};

		struct Page final
		{
			State state{ State::Absent };
			uint32_t size{ 0 };
			uint32_t firstDependency{ 0 };
			uint32_t dependencyCount{ 0 };
			uint32_t slot{ 0xFFFFFFFFu };
			uint32_t dependents{ 0 };     // 常駐している、このページに直接依存するページの数
			uint64_t lastUsed{ 0 };
			uint64_t lastWanted{ 0 };     // 最後に要求(または依存として要求)されたフレーム
			float priority{ 0.0f };
			bool wanted{ false };
		};

		struct Mesh final
		{
			bool live{ false };
			std::vector<Page> pages{};
			std::vector<uint32_t> dependencies{};
		};

		struct PendingSlot final
		{
			uint32_t slot{ 0 };
			uint64_t freeAtFrame{ 0 };
		};

		[[nodiscard]] Page* Find(PageRef page);
		[[nodiscard]] const Page* Find(PageRef page) const;
		void MarkWanted(PageRef page, float priority);
		void TouchDependencyClosure(uint32_t mesh, uint32_t page);
		[[nodiscard]] bool DependenciesResident(uint32_t mesh, const Page& page) const;
		[[nodiscard]] bool IsWantedNow(const Page& page) const;
		/** 追い出せるページのうち最後に使ったのが最も古いもの(無ければ false)。exclude* はこの導入の依存(追い出さない)。 */
		[[nodiscard]] bool FindEvictionCandidate(PageRef& outPage, const std::vector<std::vector<uint8_t>>& protectedPages) const;
		/** 有効な待ちのページの依存閉包(追い出さない)。メッシュ × ページのビット表。 */
		[[nodiscard]] std::vector<std::vector<uint8_t>> BuildProtectedDependencies() const;
		void Evict(PageRef page, std::vector<Eviction>& outEvictions);

		Config _config{};
		std::vector<Mesh> _meshes{};
		std::vector<uint32_t> _freeMeshes{};
		std::vector<uint32_t> _freeSlots{};
		std::vector<PendingSlot> _pendingSlots{};
		uint64_t _frame{ 0 };
		uint32_t _loading{ 0 };
		uint64_t _installs{ 0 };
		uint64_t _evictions{ 0 };
		std::vector<PageRef> _cancelled{};
	};
}
