#pragma once

#include <cstdint>

namespace zen
{
	/**
	 * スタックフレーム 1 個の解決結果。固定長(assert 経路でヒープを使わない)。
	 * 関数名が解決できなくても moduleName + (address - moduleBase) は埋めるので、後から PDB で引ける。
	 */
	struct StackFrameSymbol final
	{
		uint64_t address{ 0 };
		uint64_t moduleBase{ 0 };
		uint32_t line{ 0 }; // 0 = 不明
		char moduleName[64]{};
		char function[256]{};
		char file[260]{};
	};
}

namespace zen::detail
{
	/**
	 * スタックの取得(Capture)と解決(Symbolize)を分けた 2 段 API。
	 * - Capture: 生アドレスだけ。安価で、シンボル解決の仕組みに依存しない。
	 * - Symbolize: 関数名・ファイル・行へ解決する。プロセスが健全な前提(assert 経路)。解決できない
	 *   プラットフォームでは実機で解決せず、アドレス+モジュールを残してホスト側で後から解決する。
	 * 汎用実装は何も取れない(0 フレーム)。
	 */
	class PlatformBaseStackWalk
	{
	public:
		[[nodiscard]] static uint32_t Capture(
			[[maybe_unused]] void** frames, [[maybe_unused]] uint32_t maxFrames, [[maybe_unused]] uint32_t skipFrames) noexcept
		{
			return 0;
		}

		static void Symbolize(const void* const* frames, uint32_t count, StackFrameSymbol* outSymbols) noexcept
		{
			for (uint32_t index{ 0 }; index < count; ++index)
			{
				outSymbols[index] = StackFrameSymbol{};
				outSymbols[index].address = reinterpret_cast<uint64_t>(frames[index]);
			}
		}
	};
}
