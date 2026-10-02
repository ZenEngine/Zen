// @thirdparty Begin - agfx
// ブレンドの場面は agfx の src/agfx/agfx_tests/tests/blend_common.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
import SceneCommon;

cbuffer BlendPush : register(b0)
{
	float4 color;       // 全画面(ソース)の色
	float4 columnScale; // 柱 i の基本色に掛ける倍率
	float4 columnAlpha; // 柱 i のアルファ
};

struct BlendVsOut
{
	float4 pos : SV_Position;
	float4 color : COLOR0;
};

// 下地: 色とアルファの違う 3 本の柱(18 頂点)。
[shader("vertex")]
BlendVsOut VsBlendColumns(uint id : SV_VertexID)
{
	const uint column = id / 6;
	BlendVsOut o;
	o.pos = float4(ColumnCorner(column, id % 6), 0.0, 1.0);
	o.color = float4(kPrimary[column] * columnScale[column], columnAlpha[column]);
	return o;
}

// ソース: 画面全体(6 頂点)。
[shader("vertex")]
BlendVsOut VsBlendFullscreen(uint id : SV_VertexID)
{
	BlendVsOut o;
	o.pos = float4(FullscreenCorner(id), 0.0, 1.0);
	o.color = color;
	return o;
}

[shader("pixel")]
float4 PsBlendColor(BlendVsOut i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
