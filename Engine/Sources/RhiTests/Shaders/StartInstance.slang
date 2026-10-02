// @thirdparty Begin - agfx
// 複数コマンドの間接描画の場面(列 3 本)は agfx の src/agfx/agfx_tests/tests/indirect_common.cpp /
// test_draw_indirect_multi.cpp / test_draw_indexed_indirect_multi.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden から組み直した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 間接コマンドの識別を startInstance で行う検証(SM 6.8 の SV_StartInstanceLocation)。
// producer は列 c のコマンドに startInstance = c を書き、頂点シェーダは SV_StartInstanceLocation から列を得る。
// 頂点は SV_VertexID(0 から)だけで決まるので、列ごとの差は startInstance を読めたときにしか出ない。
// VS は sm_6_8 でコンパイルする(CompileShaders.ps1 の Profile)。producer は sm_6_6。

cbuffer StartInstancePush : register(b0)
{
	uint argsUav;      // 間接引数バッファ(RWByteAddressBuffer)
	uint countUav;     // カウントバッファ(RWByteAddressBuffer、先頭 4 バイト)
	uint commandCount; // producer が書くコマンド数
	uint pad0;
};

static const float3 kStartInstanceColors[3] = { float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1) };

// 列 column の角。0 = 左下, 1 = 右下, 2 = 右上, 3 = 左上。列 c は NDC x = [-0.85 + 0.6c, +0.5) × y = [-0.5, 0.5]。
float2 StartInstanceColumnCorner(uint column, uint corner)
{
	const float x0 = -0.85 + 0.6 * float(column);
	const float x1 = x0 + 0.5;
	const float2 corners[4] = { float2(x0, -0.5), float2(x1, -0.5), float2(x1, 0.5), float2(x0, 0.5) };
	return corners[corner];
}

uint StartInstanceAppendSlot()
{
	DescriptorHandle<RWByteAddressBuffer> countBuffer = (DescriptorHandle<RWByteAddressBuffer>)countUav;
	uint slotIndex;
	countBuffer.InterlockedAdd(0, 1, slotIndex);
	return slotIndex;
}

// D3D12_DRAW_ARGUMENTS: vertexCount = 6, instanceCount = 1, startVertex = 0, startInstance = 列。
[shader("compute")]
[numthreads(3, 1, 1)]
void CsStartInstanceProduceDraw(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= commandCount)
	{
		return;
	}
	DescriptorHandle<RWByteAddressBuffer> args = (DescriptorHandle<RWByteAddressBuffer>)argsUav;
	args.Store4(StartInstanceAppendSlot() * 16, uint4(6, 1, 0, tid.x));
}

// D3D12_DRAW_INDEXED_ARGUMENTS: indexCount = 6, instanceCount = 1, startIndex = 0, baseVertex = 0, startInstance = 列。
[shader("compute")]
[numthreads(3, 1, 1)]
void CsStartInstanceProduceDrawIndexed(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= commandCount)
	{
		return;
	}
	DescriptorHandle<RWByteAddressBuffer> args = (DescriptorHandle<RWByteAddressBuffer>)argsUav;
	const uint s = StartInstanceAppendSlot();
	args.Store4(s * 20, uint4(6, 1, 0, 0));
	args.Store(s * 20 + 16, tid.x);
}

struct StartInstanceVsOut
{
	float4 position : SV_Position;
	float4 color : COLOR0;
};

// D3D の約束どおりなら SV_InstanceID は 0 から数える(startInstance を含まない)。破れていたらマゼンタにして golden から外す。
float4 StartInstanceColor(uint column, uint instanceId)
{
	return instanceId == 0 ? float4(kStartInstanceColors[min(column, 2u)], 1.0) : float4(1, 0, 1, 1);
}

// 非インデックス: SV_VertexID は 0..5(startVertex = 0)。
[shader("vertex")]
StartInstanceVsOut VsStartInstanceColumn(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID, uint startInstance : SV_StartInstanceLocation)
{
	const uint corners[6] = { 0, 1, 2, 0, 2, 3 };
	StartInstanceVsOut o;
	o.position = float4(StartInstanceColumnCorner(startInstance, corners[vertexId % 6]), 0.0, 1.0);
	o.color = StartInstanceColor(startInstance, instanceId);
	return o;
}

// インデックス: SV_VertexID はインデックス値(0..3 の角)。全コマンドが同じ 6 インデックスを使う。
[shader("vertex")]
StartInstanceVsOut VsStartInstanceColumnIndexed(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID, uint startInstance : SV_StartInstanceLocation)
{
	StartInstanceVsOut o;
	o.position = float4(StartInstanceColumnCorner(startInstance, vertexId & 3u), 0.0, 1.0);
	o.color = StartInstanceColor(startInstance, instanceId);
	return o;
}

[shader("pixel")]
float4 PsStartInstanceColumn(StartInstanceVsOut i) : SV_Target0
{
	return i.color;
}
// @thirdparty End - agfx
