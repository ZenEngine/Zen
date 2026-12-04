#pragma once
#include <cstdint>

namespace zen
{
	/**
	* テンポラル履歴(TAA/SSR/雲/霧/DOF/Hi-Z/露出)が「前フレームの内容を信用してよいか」を判定するキー。
	*
	*  - frameIndex : Engine のフレーム番号(単調増加)。履歴は `lastProduced + 1` のフレームでだけ連続とみなす
	*                 (TAA の OFF→ON、描画スキップ、長い非表示は不連続 = 無効)。
	*  - epoch      : view 単位の履歴世代。カメラカット・シーン差し替え・サムネイルのジョブ切替等で
	*                 ViewportContext::InvalidateTemporalHistory() が進める。前フレーム行列(ViewHistory)と
	*                 色履歴(HistoryTexture 群)と露出適応が**同じ世代**で一括無効化される。
	*
	* HistoryTexture::Import と各パスはこのキーを RenderView::GetHistoryKey() から受け取り、内部で世代/連続性を
	* 照合する = 無効化の箇所ごとに履歴を列挙しなくてよい(漏れが構造的に起きない)。
	*/
	struct TemporalHistoryKey final
	{
		uint64_t frameIndex{ 0 };
		uint32_t epoch{ 0 };
	};
}
