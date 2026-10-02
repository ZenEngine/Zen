// @thirdparty Begin - agfx
// MRT の場面(2 枚へ別々のランプを書き、コンピュートで合算する)は agfx の src/agfx/agfx_tests/tests/mrt_common.cpp と
// data/tests/golden を基に組み直した(agfx のシェーダ本体は参照していない)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

cbuffer MrtPush : register(b0)
{
	uint source0;     // ターゲット 0 の SRV
	uint source1;     // ターゲット 1 の SRV
	uint destination; // 合算先の UAV
	uint width;
	uint height;
};

[shader("vertex")]
float4 VsMrtFullscreen(uint id : SV_VertexID) : SV_Position
{
	const float2 uv = float2((id << 1) & 2, id & 2);
	return float4(uv * float2(2, -2) + float2(-1, 1), 0.0, 1.0);
}

struct MrtRampOut
{
	float4 target0 : SV_Target0;
	float4 target1 : SV_Target1;
};

// ターゲット 0 = 赤が画素の x、ターゲット 1 = 緑が画素の y(UNORM8 でちょうど x / y になる)。
[shader("pixel")]
MrtRampOut PsMrtRamps(float4 pos : SV_Position)
{
	MrtRampOut o;
	o.target0 = float4(floor(pos.x) / 255.0, 0.0, 0.0, 1.0);
	o.target1 = float4(0.0, floor(pos.y) / 255.0, 0.0, 1.0);
	return o;
}

// 2 枚を読んで足し、合算先へ書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsMrtAdd(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	DescriptorHandle<Texture2D<float4>> handle0 = (DescriptorHandle<Texture2D<float4>>)source0;
	DescriptorHandle<Texture2D<float4>> handle1 = (DescriptorHandle<Texture2D<float4>>)source1;
	DescriptorHandle<RWTexture2D<float4>> outHandle = (DescriptorHandle<RWTexture2D<float4>>)destination;
	Texture2D<float4> texture0 = handle0;
	Texture2D<float4> texture1 = handle1;
	RWTexture2D<float4> output = outHandle;
	const float3 sum = texture0.Load(int3(tid.xy, 0)).rgb + texture1.Load(int3(tid.xy, 0)).rgb;
	output[tid.xy] = float4(saturate(sum), 1.0);
}
// @thirdparty End - agfx
