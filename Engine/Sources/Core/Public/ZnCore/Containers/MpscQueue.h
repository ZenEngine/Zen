#pragma once
#include <atomic>
#include <new> // std::hardware_destructive_interference_size

// 由来: Dmitry Vyukov "Intrusive MPSC node-based queue"(1024cores.net)の公知アルゴリズムを
// Zen の規約で再実装(識別子・コメントのみ変更。ロジックは原典どおり)。

namespace zen
{
	/** MpscQueue の intrusive ノード基底。要素型はこれを public 継承する。 */
	struct MpscQueueNode
	{
		std::atomic<MpscQueueNode*> next{ nullptr };
	};

	// C4324: alignas(cache line) で意図的にパディングして false sharing を避けるための構造(=設計どおり)。
	// /WX でエラー化するため、この 1 クラスに限定して抑止する(BoundedSpscQueue と同じ流儀)。
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif

	/**
	* 多生産者・単一消費者(MPSC)の intrusive キュー。
	*
	* - **Push は wait-free**(atomic exchange 1 回 + store 1 回。ロック/ヒープ確保なし)。任意スレッドから可。
	* - **Pop は単一の消費者スレッド専用**(内部 _tail は非 atomic=消費者の私有)。
	* - **Pop の nullptr は「空」を意味しない**: 生産者が exchange と link store の間にいる
	*   「中間状態」でも nullptr が返る(要素は論理的には積まれている)。消費者はリトライ/スリープの
	*   判断を自前で行うこと(スリープ前にフラグを立てて再ポーリングする eventcount 型が定石。
	*   Logger の実装が使用例)。
	* - ノードの寿命は利用側の責務(キューは所有しない)。破棄前に必ずドレインすること。
	*/
	class MpscQueue final
	{
	public:
		MpscQueue() noexcept
			: _head{ &_stub }
			, _tail{ &_stub }
		{
		}

		MpscQueue(const MpscQueue&) = delete;
		MpscQueue& operator=(const MpscQueue&) = delete;

		/** 末尾へ積む(wait-free・任意スレッド)。node は Pop で返るまで生存必須(キューは所有しない)。 */
		void Push(MpscQueueNode* node) noexcept
		{
			node->next.store(nullptr, std::memory_order::relaxed);
			MpscQueueNode* const prev{ _head.exchange(node, std::memory_order::acq_rel) };
			// prev → node の連結が完了するまでの一瞬、消費者からこの node は辿れない(中間状態)。
			prev->next.store(node, std::memory_order::release);
		}

		/**
		* 先頭を取り出す(**消費者スレッド専用**)。nullptr = 空 or 中間状態(クラスコメント参照)。
		* 返ったノードの所有権は呼び出し側へ戻る(解放/再利用可)。
		*/
		[[nodiscard]] MpscQueueNode* Pop() noexcept
		{
			MpscQueueNode* tail{ _tail };
			MpscQueueNode* next{ tail->next.load(std::memory_order::acquire) };
			if (tail == &_stub)
			{
				if (next == nullptr)
				{
					return nullptr; // 空(または stub 直後の中間状態)
				}
				_tail = next;
				tail = next;
				next = next->next.load(std::memory_order::acquire);
			}
			if (next != nullptr)
			{
				_tail = next;
				return tail;
			}
			// tail が最後の 1 個に見える: head と一致しなければ生産者が link 前(中間状態)= 出直す。
			if (tail != _head.load(std::memory_order::acquire))
			{
				return nullptr;
			}
			// stub を差し込み、最後の 1 個を取り出せる形にする(Vyukov 原典の手順)。
			Push(&_stub);
			next = tail->next.load(std::memory_order::acquire);
			if (next != nullptr)
			{
				_tail = next;
				return tail;
			}
			return nullptr;
		}

	private:
#ifdef __cpp_lib_hardware_interference_size
		static constexpr size_t kCacheLineSize{ std::hardware_destructive_interference_size };
#else
		static constexpr size_t kCacheLineSize{ 64 };
#endif

		// false sharing 対策: 生産端(_head=全生産者が exchange で叩く)と消費端(_tail=消費者私有)を
		// 別キャッシュラインへ分離する。同居させると生産者の書き込みが消費者のラインを毎 push 無効化する
		// (_stub.next は両側が触る構造上の共有点なので分離対象外=消費端側に置く)。
		alignas(kCacheLineSize) std::atomic<MpscQueueNode*> _head; // 生産端(多スレッド)
		alignas(kCacheLineSize) MpscQueueNode* _tail;              // 消費端(消費者スレッド私有)
		MpscQueueNode _stub{};
	};

#if defined(_MSC_VER)
#pragma warning(pop)
#endif
}
