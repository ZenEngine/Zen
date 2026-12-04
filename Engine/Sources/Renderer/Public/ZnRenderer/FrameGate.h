#pragma once
#include <cstdint>

namespace zen
{
	/**
	* 「フレームに 1 回」ゲート(海洋/地形の cut・GPU パスがビューポート数に依らず 1 回だけ走るため)。
	* 入力は各 ViewportContext の FrameCount(= view.GetFrameIndex())で、コンテキストごとに値が違う
	* (生成時期がばらばら)が、どれも毎フレーム +1 だけ進む。この性質だけを使って新フレームを検出する:
	*   - 今フレームで見た値の集合 S を持つ。呼び出し値 c について
	*     c ∈ S      → 同フレームの再呼び出し(別ペインの同一 view 等)= skip
	*     c−1 ∈ S    → 見たことのあるコンテキストが 1 進んだ = 新フレーム。S = {c} にして run
	*     それ以外   → 同フレームの別コンテキスト(初出)= S に加えて skip(先頭のコンテキストが駆動する)
	*   - S が空(最初の呼び出し)は run。
	* 旧実装(単調カウンタ = 最大カウンタのビューだけが駆動)は、最大カウンタのビューが閉じると
	* 若いカウンタが追い付くまで数千フレーム凍結した。この方式はどのコンテキストが消えても次フレームで復帰する。
	*/
	class FrameGate final
	{
	public:
		static constexpr uint32_t kMaxContexts{ 8 };

		/** 新フレームの最初の呼び出しなら true(呼び側が処理を行う)。 */
		[[nodiscard]] bool Begin(const uint64_t frameIndex) noexcept
		{
			if (_count == 0)
			{
				_seen[0] = frameIndex;
				_count = 1;
				return true;
			}
			for (uint32_t i = 0; i < _count; ++i)
			{
				if (_seen[i] == frameIndex)
				{
					return false;
				}
			}
			for (uint32_t i = 0; i < _count; ++i)
			{
				if (_seen[i] + 1 == frameIndex)
				{
					_seen[0] = frameIndex;
					_count = 1;
					return true;
				}
			}
			if (_count < kMaxContexts)
			{
				_seen[_count++] = frameIndex;
			}
			return false;
		}

		void Reset() noexcept { _count = 0; }

	private:
		uint64_t _seen[kMaxContexts]{};
		uint32_t _count{ 0 };
	};
}
