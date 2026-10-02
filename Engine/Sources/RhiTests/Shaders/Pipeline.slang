// @thirdparty Begin - agfx
// PSO の種類ごと(VS+PS / VS のみ / MS+PS / MS のみ / AS+MS+PS / AS+MS のみ)の描画の場面は agfx の
// src/agfx/agfx_tests/tests/pipeline_cache_common.cpp と test_pipeline_cache_*.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden から組み直した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
import TwoTriangles;

cbuffer PipelinePush : register(b0)
{
	float4 tint;         // 色版: 三角形の色
	uint halfIndex;      // 0 = 左三角形, 1 = 右三角形
	float depthValue;    // 三角形の clip z(深度のみ版: 0.25 / 0.35)
	uint sourceSrv;      // 深度の読み出し: D32 の SRV(R32_FLOAT)
	uint destinationUav; // 深度の読み出し: RGBA32F の UAV
	uint width;
	uint height;
	uint pad0;
	uint pad1;
};

struct PipelineVertex
{
	float4 position : SV_Position;
	// SV_Position だけの頂点構造体は `out vertices` 修飾が落ちる(Mesh.slang 参照)ので varying を 1 つ持たせる。
	nointerpolation uint pad : PIPELINE_PAD;
};

PipelineVertex MakePipelineVertex(uint halfSel, uint thread)
{
	PipelineVertex v;
	v.position = float4(kTwoTriangles[halfSel][thread], depthValue, 1.0);
	v.pad = 0;
	return v;
}

// Draw(3)。
[shader("vertex")]
PipelineVertex VsPipelineHalf(uint vertexId : SV_VertexID)
{
	return MakePipelineVertex(halfIndex, vertexId);
}

// DispatchMesh(1, 1, 1)。
[shader("mesh")]
[numthreads(3, 1, 1)]
[outputtopology("triangle")]
void MsPipelineHalf(uint3 gtid : SV_GroupThreadID, OutputVertices<PipelineVertex, 3> verts, OutputIndices<uint3, 1> tris)
{
	SetMeshOutputCounts(3, 1);
	verts[gtid.x] = MakePipelineVertex(halfIndex, gtid.x);
	if (gtid.x == 0)
	{
		tris[0] = uint3(0, 1, 2);
	}
}

struct PipelinePayload
{
	uint halfSel;
};

// task が三角形の選択を payload で mesh へ渡す。
[shader("amplification")]
[numthreads(1, 1, 1)]
void AsPipelineHalf()
{
	PipelinePayload p;
	p.halfSel = halfIndex;
	DispatchMesh(1, 1, 1, p);
}

[shader("mesh")]
[numthreads(3, 1, 1)]
[outputtopology("triangle")]
void MsPipelineHalfPayload(uint3 gtid : SV_GroupThreadID, in payload PipelinePayload p,
	OutputVertices<PipelineVertex, 3> verts, OutputIndices<uint3, 1> tris)
{
	SetMeshOutputCounts(3, 1);
	verts[gtid.x] = MakePipelineVertex(p.halfSel, gtid.x);
	if (gtid.x == 0)
	{
		tris[0] = uint3(0, 1, 2);
	}
}

[shader("pixel")]
float4 PsPipelineTint(PipelineVertex i) : SV_Target0
{
	return tint;
}

// 深度(D32 を R32_FLOAT の SRV で読む)を RGBA32F の RGB へ写す。画素ごとの Load = nearest / clamp の標本と同じ。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsPipelineDepthToFloat4(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	DescriptorHandle<Texture2D<float>> sourceHandle = (DescriptorHandle<Texture2D<float>>)sourceSrv;
	DescriptorHandle<RWTexture2D<float4>> outHandle = (DescriptorHandle<RWTexture2D<float4>>)destinationUav;
	Texture2D<float> source = sourceHandle;
	RWTexture2D<float4> output = outHandle;
	const float depth = source.Load(int3(tid.xy, 0));
	output[tid.xy] = float4(depth, depth, depth, 1.0);
}
// @thirdparty End - agfx
