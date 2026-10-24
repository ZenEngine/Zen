// @thirdparty Begin - agfx
// インデックス描画(u32 / u16 / 線)の場面は agfx の src/agfx/agfx_tests/tests/test_draw_indexed.cpp /
// test_draw_indexed_u16.cpp / test_draw_lines_indexed.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden の画素から再構成した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

cbuffer RasterIndexedPush : register(b0)
{
	uint indexedVertices; // 頂点バッファ(stride 32: float2 位置 + float2 詰め物 + float4 色)の SRV
	uint3 indexedPad;
};

struct RasterIndexedVsOut
{
	float4 pos   : SV_Position;
	float4 color : COLOR0;
};

[shader("vertex")]
RasterIndexedVsOut VsRasterIndexed(uint id : SV_VertexID)
{
	// index は push 定数由来で描画単位に一様。
	ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)indexedVertices;
	const uint base = id * 32;
	RasterIndexedVsOut o;
	o.pos = float4(asfloat(vertices.Load2(base)), 0.0, 1.0);
	o.color = asfloat(vertices.Load4(base + 16));
	return o;
}

[shader("pixel")]
float4 PsRasterIndexed(RasterIndexedVsOut i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
