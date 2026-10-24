// @thirdparty Begin - agfx
// インライン RayQuery の golden 照合用カーネル(三角形の確定ヒット・バリセントリック/プリミティブ/インスタンス ID・
// 非不透明候補の棄却)は agfx の src/agfx/agfx_tests/tests/test_rt_*.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。カメラと色の式はテストの記述と golden の画素から復元した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 1 スレッド = 64x64 R8G8B8A8_UNORM の UAV の 1 画素。Dispatch(8, 8, 1)。
// カメラは正射影: 画素中心 → NDC(行 0 が上、+Y が上)、原点 z = -1 から +Z へ撃つ。ミスは (0, 0, 0, 1)。

cbuffer RayGoldenPush : register(b0)
{
	uint tlasIndex;      // TLAS の SRV(push 定数由来 = 一様)
	uint outputUavIndex; // 出力テクスチャの UAV(push 定数由来 = 一様)
	uint pad0;
	uint pad1;
};

RayDesc MakeGoldenPixelRay(uint2 p, uint2 size)
{
	const float2 ndc = float2((p.x + 0.5) / size.x * 2.0 - 1.0, 1.0 - (p.y + 0.5) / size.y * 2.0);
	RayDesc ray;
	ray.Origin = float3(ndc, -1.0);
	ray.Direction = float3(0.0, 0.0, 1.0);
	ray.TMin = 0.0;
	ray.TMax = 100.0;
	return ray;
}

RaytracingAccelerationStructure GoldenTlas()
{
	DescriptorHandle<RaytracingAccelerationStructure> handle = (DescriptorHandle<RaytracingAccelerationStructure>)tlasIndex;
	return handle;
}

RWTexture2D<float4> GoldenOutput()
{
	DescriptorHandle<RWTexture2D<float4>> handle = (DescriptorHandle<RWTexture2D<float4>>)outputUavIndex;
	return handle;
}

// 確定した三角形ヒット → (1, t * 0.5, 0, 1)。非不透明候補が来ても必ず確定する。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsRayGoldenTrace(uint3 tid : SV_DispatchThreadID)
{
	RWTexture2D<float4> output = GoldenOutput();
	uint2 size;
	output.GetDimensions(size.x, size.y);
	if (tid.x >= size.x || tid.y >= size.y)
	{
		return;
	}

	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(GoldenTlas(), RAY_FLAG_NONE, 0xFF, MakeGoldenPixelRay(tid.xy, size));
	while (query.Proceed())
	{
		if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
		{
			query.CommitNonOpaqueTriangleHit();
		}
	}
	float4 color = float4(0.0, 0.0, 0.0, 1.0);
	if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
	{
		color = float4(1.0, query.CommittedRayT() * 0.5, 0.0, 1.0);
	}
	output[tid.xy] = color;
}

// 確定ヒットの属性 → (bary.x, bary.y, (PrimitiveIndex + InstanceID) / 8, 1)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsRayGoldenAttributes(uint3 tid : SV_DispatchThreadID)
{
	RWTexture2D<float4> output = GoldenOutput();
	uint2 size;
	output.GetDimensions(size.x, size.y);
	if (tid.x >= size.x || tid.y >= size.y)
	{
		return;
	}

	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(GoldenTlas(), RAY_FLAG_NONE, 0xFF, MakeGoldenPixelRay(tid.xy, size));
	while (query.Proceed())
	{
		if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
		{
			query.CommitNonOpaqueTriangleHit();
		}
	}
	float4 color = float4(0.0, 0.0, 0.0, 1.0);
	if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
	{
		const float2 bary = query.CommittedTriangleBarycentrics();
		const float id = float(query.CommittedPrimitiveIndex() + query.CommittedInstanceID()) / 8.0;
		color = float4(bary.x, bary.y, id, 1.0);
	}
	output[tid.xy] = color;
}

// 非不透明候補はすべて棄却する(候補ループで記録だけして確定しない)。
// 確定(= 不透明ジオメトリ)→ (1, t * 0.5, 0, 1)、候補を見たが棄却 → (0, 0, 1, 1)、ミス → 黒。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsRayGoldenOpacity(uint3 tid : SV_DispatchThreadID)
{
	RWTexture2D<float4> output = GoldenOutput();
	uint2 size;
	output.GetDimensions(size.x, size.y);
	if (tid.x >= size.x || tid.y >= size.y)
	{
		return;
	}

	RayQuery<RAY_FLAG_NONE> query;
	query.TraceRayInline(GoldenTlas(), RAY_FLAG_NONE, 0xFF, MakeGoldenPixelRay(tid.xy, size));
	bool skipped = false;
	while (query.Proceed())
	{
		if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE)
		{
			skipped = true;
		}
	}
	float4 color = float4(0.0, 0.0, 0.0, 1.0);
	if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
	{
		color = float4(1.0, query.CommittedRayT() * 0.5, 0.0, 1.0);
	}
	else if (skipped)
	{
		color = float4(0.0, 0.0, 1.0, 1.0);
	}
	output[tid.xy] = color;
}
// @thirdparty End - agfx
