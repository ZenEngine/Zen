#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace zen::shader_compiler
{
	/**
	* DXIL の逆アセンブリから「同じ関数の同じ descriptor index に、nonuniform の印付きと無印のハンドル生成
	* (createHandleFromHeap)が混在」を探す。返り値 = 混在した "関数名:SSA 名"(空 = 見つからない)。値がすべて同じ phi
	* (分岐の合流で同じ値を受けるだけ)は元の値へ辿る。
	*
	* 狙う壊れ方: DXC -O1 は、同じ index のハンドルを分岐の中と合流後の両方で作ると、合流後のハンドル(index を phi で
	* 受けたもの)から nonuniform の印を落とす。ソースで全部に nonuniform を付けていても起きる。分岐の中の印付きは残るので
	* 「印付きと無印の混在」として見える(ZenShaderCompilerOptions.h の kDefaultShaderOptimization)。
	*
	* **既知の壊れ方を拾う近似の検査であって、通れば安全という保証ではない**:
	*   - 取りこぼし: 非一様な index を全部無印で使っている(ソースでの付け忘れ)/ 自明でない phi・計算を挟む。
	*   - 誤検出: 一様な index に、保守的に付けた nonuniform と無印の参照が同じ関数に残っている(結果は正しいが拒否する。
	*     その場合は付け方をどちらかに揃える)。
	*/
	[[nodiscard]] std::vector<std::string> FindMixedNonUniformHandles(std::string_view disassembly);

	enum class NonUniformCheckResult
	{
		Consistent,  // 混在なし
		Mixed,       // 混在あり(error に index と直し方)
		CheckFailed, // dxcompiler が読めない・逆アセンブルできない(検査を黙って飛ばさない)
	};

	/** DXIL を dxcompiler.dll(この exe と同じフォルダ。Slang が使うものと同じ)で逆アセンブルし、上の検査を掛ける。 */
	[[nodiscard]] NonUniformCheckResult CheckDxilNonUniformConsistency(const void* dxil, size_t size, std::string& error);
}
