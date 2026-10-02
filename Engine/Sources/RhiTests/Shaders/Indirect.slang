// @thirdparty Begin - agfx
// 間接実行(Draw / DrawIndexed / DispatchMesh / Dispatch)の場面は agfx の src/agfx/agfx_tests/tests/indirect_common.cpp と
// test_draw_*indirect*.cpp / test_dispatch_indirect.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden から組み直した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 列 c(0..2)は NDC x = [-0.85 + 0.6c, +0.5) × y = [-0.5, 0.5]、色は赤 / 緑 / 青。
// Zen の間接シグネチャはコマンドごとのルート定数(drawID)を注入しないので、列番号は間接引数の中に埋めて運ぶ:
//   Draw = 頂点数 6(c + 1)(開始 0)、DrawIndexed = startIndex (6c)、DispatchMesh = グループ数 X (c + 1)。

cbuffer IndirectPush : register(b0)
{
	uint argsUav;        // 間接引数バッファ(RWByteAddressBuffer)
	uint countUav;       // カウントバッファ(RWByteAddressBuffer、先頭 4 バイト)
	uint commandCount;   // producer が書くコマンド数(1 / 3)。producer は常に 3 スレッド起動し自分で打ち切る
	uint verticesSrv;    // インデックス描画の頂点(ByteAddressBuffer、float2 pos + float2 pad = 16 バイト)
	uint destinationUav; // dispatch 版の出力(RWTexture2D<float4>)
	uint width;
	uint height;
	uint pad0;
};

static const uint kIndirectColumns = 3;
static const float3 kIndirectColors[3] = { float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1) };

// 列 column の角。0 = 左下, 1 = 右下, 2 = 右上, 3 = 左上(ホストの頂点表と同じ並び)。
float2 IndirectColumnCorner(uint column, uint corner)
{
	const float x0 = -0.85 + 0.6 * float(column);
	const float x1 = x0 + 0.5;
	const float2 corners[4] = { float2(x0, -0.5), float2(x1, -0.5), float2(x1, 0.5), float2(x0, 0.5) };
	return corners[corner];
}

float4 IndirectColumnColor(uint column)
{
	return float4(kIndirectColors[min(column, 2u)], 1.0);
}

// ---- producer(1 グループ × 3 スレッド)。InterlockedAdd でスロットを取って追記する ----
// 列 = スレッド番号(位置と色は列から決まるので、追記順が非決定でも画像は決定的)。
uint IndirectAppendSlot()
{
	DescriptorHandle<RWByteAddressBuffer> countBuffer = (DescriptorHandle<RWByteAddressBuffer>)countUav;
	uint slotIndex;
	countBuffer.InterlockedAdd(0, 1, slotIndex);
	return slotIndex;
}

// D3D12_DRAW_ARGUMENTS(16 B): vertexCount, instanceCount, startVertex, startInstance
[shader("compute")]
[numthreads(3, 1, 1)]
void CsIndirectProduceDraw(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= commandCount)
	{
		return;
	}
	DescriptorHandle<RWByteAddressBuffer> args = (DescriptorHandle<RWByteAddressBuffer>)argsUav;
	const uint s = IndirectAppendSlot();
	// 列番号は頂点数で運ぶ(コマンド i = 列 0..i を 6(i+1) 頂点で描く。同じ色の重ね塗りなので順序に依存しない)。
	// startVertex は使わない: D3D の SV_VertexID は StartVertexLocation を含まない(0 から数える)。
	args.Store4(s * 16, uint4(6 * (tid.x + 1), 1, 0, 0));
}

// D3D12_DRAW_INDEXED_ARGUMENTS(20 B): indexCount, instanceCount, startIndex, baseVertex, startInstance
[shader("compute")]
[numthreads(3, 1, 1)]
void CsIndirectProduceDrawIndexed(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= commandCount)
	{
		return;
	}
	DescriptorHandle<RWByteAddressBuffer> args = (DescriptorHandle<RWByteAddressBuffer>)argsUav;
	const uint s = IndirectAppendSlot();
	args.Store4(s * 20, uint4(6, 1, 6 * tid.x, 0));
	args.Store(s * 20 + 16, 0);
}

// D3D12_DISPATCH_MESH_ARGUMENTS(12 B): x, y, z
// 列を ThreadGroupCountX = column + 1 に埋める。MS は SV_GroupID.x を列として描くので、コマンド i は列 0..i を描く
// (重ね塗りは同色なので画像は golden と一致)。DispatchMeshIndirect は count バッファを取らないため、
// ホストは maxCount = 3 で呼び、producer が使わないスロットへ (0,1,1)(= 0 グループ)を書く。
// count は readback で「producer が commandCount 本だけ出した」ことを確かめるためだけに数える。
[shader("compute")]
[numthreads(3, 1, 1)]
void CsIndirectProduceDrawMesh(uint3 tid : SV_DispatchThreadID)
{
	DescriptorHandle<RWByteAddressBuffer> args = (DescriptorHandle<RWByteAddressBuffer>)argsUav;
	if (tid.x >= commandCount)
	{
		args.Store3(tid.x * 12, uint3(0, 1, 1));
		return;
	}
	args.Store3(tid.x * 12, uint3(tid.x + 1, 1, 1));
	DescriptorHandle<RWByteAddressBuffer> countBuffer = (DescriptorHandle<RWByteAddressBuffer>)countUav;
	countBuffer.InterlockedAdd(0, 1);
}

// D3D12_DISPATCH_ARGUMENTS(12 B): 対象サイズからグループ数を計算する(8x8)。
[shader("compute")]
[numthreads(3, 1, 1)]
void CsIndirectProduceDispatch(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= commandCount)
	{
		return;
	}
	DescriptorHandle<RWByteAddressBuffer> args = (DescriptorHandle<RWByteAddressBuffer>)argsUav;
	const uint s = IndirectAppendSlot();
	args.Store3(s * 12, uint3((width + 7) / 8, (height + 7) / 8, 1));
}

struct IndirectVsOut
{
	float4 position : SV_Position;
	nointerpolation float4 color : COLOR0;
};

// ---- consumer: 非インデックス Draw。D3D12 の非インデックス描画では SV_VertexID が StartVertexLocation から始まる ----
[shader("vertex")]
IndirectVsOut VsIndirectColumn(uint vertexId : SV_VertexID)
{
	const uint column = vertexId / 6;
	const uint corners[6] = { 0, 1, 2, 0, 2, 3 };
	IndirectVsOut o;
	o.position = float4(IndirectColumnCorner(column, corners[vertexId % 6]), 0.0, 1.0);
	o.color = IndirectColumnColor(column);
	return o;
}

// ---- consumer: インデックス Draw(位置 = 頂点バッファ、色 = インデックス値 / 4)----
// インデックス描画の SV_VertexID はインデックスバッファの値(BaseVertexLocation は 0)。
[shader("vertex")]
IndirectVsOut VsIndirectColumnIndexed(uint vertexId : SV_VertexID)
{
	DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)verticesSrv;
	ByteAddressBuffer vertices = handle;
	IndirectVsOut o;
	o.position = float4(asfloat(vertices.Load2(vertexId * 16)), 0.0, 1.0);
	o.color = IndirectColumnColor(vertexId / 4);
	return o;
}

[shader("pixel")]
float4 PsIndirectColumn(IndirectVsOut i) : SV_Target0
{
	return i.color;
}

// ---- consumer: mesh(1 グループ = 列 1 本の四角形)----
struct IndirectMeshVertex
{
	float4 position : SV_Position;
	nointerpolation float4 color : COLOR0;
};

// 注意: OutputVertices / OutputIndices を関数引数で渡すと DXC 検証が「SV_Position 未書き込み」で落ちる。
// 書き込みはエントリ関数の中で行い、ヘルパは頂点値を返すだけにする。
IndirectMeshVertex MakeIndirectColumnVertex(uint column, uint corner)
{
	IndirectMeshVertex v;
	v.position = float4(IndirectColumnCorner(column, corner), 0.0, 1.0);
	v.color = IndirectColumnColor(column);
	return v;
}

[shader("mesh")]
[numthreads(4, 1, 1)]
[outputtopology("triangle")]
void MsIndirectColumn(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID,
	OutputVertices<IndirectMeshVertex, 4> verts, OutputIndices<uint3, 2> tris)
{
	SetMeshOutputCounts(4, 2);
	verts[gtid.x] = MakeIndirectColumnVertex(groupId.x, gtid.x);
	if (gtid.x < 2)
	{
		tris[gtid.x] = gtid.x == 0 ? uint3(0, 1, 2) : uint3(0, 2, 3);
	}
}

struct IndirectColumnPayload
{
	uint column;
};

// task: 1 グループ → mesh 1 グループ。列は payload で渡す(MS は自分では列を知らない)。
[shader("amplification")]
[numthreads(1, 1, 1)]
void AsIndirectColumn(uint3 groupId : SV_GroupID)
{
	IndirectColumnPayload payload;
	payload.column = groupId.x;
	DispatchMesh(1, 1, 1, payload);
}

// 列を payload からだけ得る(payload が届かなければ全部列 0 = 赤になる)。
[shader("mesh")]
[numthreads(4, 1, 1)]
[outputtopology("triangle")]
void MsIndirectColumnPayload(uint3 gtid : SV_GroupThreadID, in payload IndirectColumnPayload payload,
	OutputVertices<IndirectMeshVertex, 4> verts, OutputIndices<uint3, 2> tris)
{
	SetMeshOutputCounts(4, 2);
	verts[gtid.x] = MakeIndirectColumnVertex(payload.column, gtid.x);
	if (gtid.x < 2)
	{
		tris[gtid.x] = gtid.x == 0 ? uint3(0, 1, 2) : uint3(0, 2, 3);
	}
}

[shader("pixel")]
float4 PsIndirectColumnMesh(IndirectMeshVertex i) : SV_Target0
{
	return i.color;
}

// ---- consumer: dispatch(画素中心を NDC にして列の内外判定。全画素を書く)----
[shader("compute")]
[numthreads(8, 8, 1)]
void CsIndirectColumn(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	DescriptorHandle<RWTexture2D<float4>> handle = (DescriptorHandle<RWTexture2D<float4>>)destinationUav;
	RWTexture2D<float4> output = handle;
	const float2 ndc = float2((tid.x + 0.5) / width * 2.0 - 1.0, 1.0 - (tid.y + 0.5) / height * 2.0);
	float4 color = float4(0, 0, 0, 1);
	for (uint c = 0; c < kIndirectColumns; ++c)
	{
		const float x0 = -0.85 + 0.6 * float(c);
		if (ndc.x >= x0 && ndc.x < x0 + 0.5 && ndc.y >= -0.5 && ndc.y < 0.5)
		{
			color = IndirectColumnColor(c);
		}
	}
	output[tid.xy] = color;
}
// @thirdparty End - agfx
