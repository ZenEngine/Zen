// @thirdparty Begin - agfx
// 深度テストの場面は agfx の src/agfx/agfx_tests/tests/depth_common.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
import SceneCommon;

cbuffer DepthPush : register(b0)
{
	float4 depths; // 柱 i の clip z(全画面のドローは depths.x)
	float4 tint;   // 柱は基本色 × tint、全画面は tint
};

struct DepthVsOut
{
	float4 pos : SV_Position;
	float4 color : COLOR0;
};

// 3 本の柱(18 頂点)。
[shader("vertex")]
DepthVsOut VsDepthColumns(uint id : SV_VertexID)
{
	const uint column = id / 6;
	DepthVsOut o;
	o.pos = float4(ColumnCorner(column, id % 6), depths[column], 1.0);
	o.color = float4(kPrimary[column], 1.0) * tint;
	return o;
}

// 画面全体(6 頂点)。
[shader("vertex")]
DepthVsOut VsDepthFullscreen(uint id : SV_VertexID)
{
	DepthVsOut o;
	o.pos = float4(FullscreenCorner(id), depths.x, 1.0);
	o.color = tint;
	return o;
}

[shader("pixel")]
float4 PsDepthColor(DepthVsOut i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
