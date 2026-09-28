#pragma once
// 資産の世代切り替えの共通語彙(Docs/Design/ResourceGenerationSwap.md §2)。地形(WorldTerrainGenerationAdoption)と
// 焼き込み配置(WorldPlacedGenerationAdoption)が同じ契約で使う: 準備は消費者ごと・採用は依存する消費者一式が Ready になってから 1 回。
#include <cstdint>

namespace zen
{
	/** 消費者 1 つの、新世代に対する準備の状態。 */
	enum class GenerationPrepareState : uint8_t
	{
		Preparing, // 準備中(非同期 / 依存待ち)。旧世代を使い続ける
		Ready,     // 公開するだけの状態(失敗し得る準備は全て済んだ)
		Failed,    // 準備に失敗(この世代は採用しない。旧世代を維持し、再要求は次の世代で)
	};
}
