// @thirdparty Begin - agfx
// 描画パラメータ(firstIndex / instanceCount / firstInstance)の場面は agfx の
// src/agfx/agfx_tests/tests/test_draw_parameters.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden の画素から再構成した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

cbuffer RasterParamsPush : register(b0)
{
	uint  paramsVertices;        // 頂点バッファ(stride 16: float2 位置 + float2 詰め物)の SRV
	uint  paramsInstanceColors;  // インスタンス色(float4 × 4)の SRV
	float paramsInstanceSpacing; // インスタンスごとの NDC x のずらし幅
	uint  paramsPad;
};

struct RasterParamsVsOut
{
	float4 pos : SV_Position;
	nointerpolation float4 color : COLOR0;
};

// SV_InstanceID は firstInstance に関係なく 0 起点(D3D12)。ずらしも色もそれで引く。
[shader("vertex")]
RasterParamsVsOut VsRasterParams(uint id : SV_VertexID, uint instance : SV_InstanceID)
{
	// index は push 定数由来で描画単位に一様。
	ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)paramsVertices;
	ByteAddressBuffer colors = (DescriptorHandle<ByteAddressBuffer>)paramsInstanceColors;
	float2 p = asfloat(vertices.Load2(id * 16));
	p.x += (float)instance * paramsInstanceSpacing;
	RasterParamsVsOut o;
	o.pos = float4(p, 0.0, 1.0);
	o.color = asfloat(colors.Load4(instance * 16));
	return o;
}

[shader("pixel")]
float4 PsRasterParams(RasterParamsVsOut i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
