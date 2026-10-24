// @thirdparty Begin - agfx
// ラスタ基本(巻き順・カリング・wireframe・線・点・discard・push 定数・ビューポート・シザー)の場面は
// agfx の src/agfx/agfx_tests/tests/raster_common.cpp / test_draw_triangle.cpp / test_viewport.cpp /
// test_scissor_rect.cpp と data/tests/golden を基に組み直した(agfx のシェーダ本体は参照していない。
// テストの記述と golden の画素から再構成した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

cbuffer RasterPush : register(b0)
{
	float4 rasterColor;          // useVertexColor == 0 のときの単色
	float  rasterDiscardX;       // 補間した NDC x がこれより大きい画素を捨てる(2 なら何も捨てない)
	uint   rasterUseVertexColor; // 1 = 頂点色 / 0 = rasterColor
	uint2  rasterPad;
};

// 左三角形(0..2)は NDC で反時計回り、右三角形(3..5)は時計回り。
static const float2 kRasterPositions[6] =
{
	float2(-0.9, -0.8), float2(-0.1, -0.8), float2(-0.5, 0.8),
	float2( 0.1, -0.8), float2( 0.5,  0.8), float2( 0.9, -0.8)
};
static const float4 kRasterColors[6] =
{
	float4(1, 0, 0, 1), float4(0, 1, 0, 1), float4(0, 0, 1, 1),
	float4(1, 1, 0, 1), float4(0, 1, 1, 1), float4(1, 0, 1, 1)
};

struct RasterVsOut
{
	float4 pos   : SV_Position;
	float4 color : COLOR0;
	float  ndcX  : TEXCOORD0;
};

// 2 三角形(6 頂点)。線・点のトポロジでも同じ頂点列を使う(LineList = 0-1, 2-3, 4-5)。
[shader("vertex")]
RasterVsOut VsRaster(uint id : SV_VertexID)
{
	RasterVsOut o;
	o.pos = float4(kRasterPositions[id], 0.0, 1.0);
	o.color = kRasterColors[id];
	o.ndcX = kRasterPositions[id].x;
	return o;
}

[shader("pixel")]
float4 PsRaster(RasterVsOut i) : SV_Target0
{
	clip(rasterDiscardX - i.ndcX);
	return (rasterUseVertexColor != 0) ? i.color : rasterColor;
}

// 中央の三角形(3 頂点、push 定数なし)。draw_triangle / viewport / scissor_rect が使う。
static const float2 kRasterTrianglePositions[3] = { float2(0.0, 0.8), float2(0.8, -0.8), float2(-0.8, -0.8) };
static const float4 kRasterTriangleColors[3] = { float4(1, 0, 0, 1), float4(0, 1, 0, 1), float4(0, 0, 1, 1) };

struct RasterTriangleVsOut
{
	float4 pos   : SV_Position;
	float4 color : COLOR0;
};

[shader("vertex")]
RasterTriangleVsOut VsRasterTriangle(uint id : SV_VertexID)
{
	RasterTriangleVsOut o;
	o.pos = float4(kRasterTrianglePositions[id], 0.0, 1.0);
	o.color = kRasterTriangleColors[id];
	return o;
}

[shader("pixel")]
float4 PsRasterTriangle(RasterTriangleVsOut i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
