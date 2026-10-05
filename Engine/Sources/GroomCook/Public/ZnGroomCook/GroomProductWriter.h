#pragma once
#include <ZnGroomCook/GroomCook.h>
#include <cstddef>
#include <vector>

namespace zen
{
	/**
	* cook の出力 → product blob('ZPRB' + GroomProduct。Docs/Design/StrandHair.md §2.2)。
	* ランタイムの ResGroom がこのバイト列を読む。同じ入力なら同じバイト列(パディングは 0)。
	*/
	[[nodiscard]] std::vector<std::byte> BuildGroomProductBlob(const GroomCooked& cooked);
}
