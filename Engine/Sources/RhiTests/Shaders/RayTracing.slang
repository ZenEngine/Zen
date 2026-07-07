// インラインレイトレース(RayQuery)のテストシェーダ。
// TLAS を bindless index で引き、1 本のレイを撃ってヒット有無と距離をバッファへ書く。

cbuffer Push : register(b0)
{
	uint tlasIndex;
	uint outputUavIndex;
};

[shader("compute")]
[numthreads(1, 1, 1)]
void CsRayQuery(uint3 tid : SV_DispatchThreadID)
{
	DescriptorHandle<RaytracingAccelerationStructure> tlasHandle = (DescriptorHandle<RaytracingAccelerationStructure>)tlasIndex;
	RaytracingAccelerationStructure tlas = tlasHandle;
	DescriptorHandle<RWByteAddressBuffer> outputHandle = (DescriptorHandle<RWByteAddressBuffer>)outputUavIndex;
	RWByteAddressBuffer output = outputHandle;

	// 原点手前(z=-1)から +Z へ。三角形は z=0 平面に置く(テスト側)ので t=1 でヒットするはず。
	RayDesc ray;
	ray.Origin = float3(0.0, 0.0, -1.0);
	ray.Direction = float3(0.0, 0.0, 1.0);
	ray.TMin = 0.0;
	ray.TMax = 100.0;

	RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
	query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
	query.Proceed();

	const bool hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
	output.Store(0, hit ? 1u : 0u);
	output.Store(4, asuint(hit ? query.CommittedRayT() : 0.0));
	output.Store(8, hit ? query.CommittedInstanceID() : 0xFFFFFFFFu);
}
