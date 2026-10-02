// @thirdparty Begin - agfx
// テクスチャサンプリング・サンプラ状態・比較サンプラ・Gather・深度テクスチャ読みの場面は agfx の
// src/agfx/agfx_tests/tests/(sampling_common.cpp / sampler_comparison_common.cpp / test_sample_*.cpp /
// test_sampler_*.cpp / test_texture_gather.cpp)と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden の画素解析から式を決めた)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// 全コンピュートは [numthreads(8,8,1)]、出力は UAV(RWTexture2D<float4>)へ直接書く。
// 層・スライス・面を持つ入力は出力の Y 方向に height 行ずつ積む(出力行 = 層 * height + y、dispatch Z = 層)。
// DescriptorHandle の index はすべて push 定数(wave 内一様)なので nonuniform は不要。

cbuffer SampleGoldenPush : register(b0)
{
	uint srcIndex;     // 入力の SRV(シードでは書き込み先の UAV)
	uint samplerIndex; // 動的サンプラの index
	uint dstIndex;     // 出力の UAV
	uint width;        // 1 層ぶんの幅
	uint height;       // 1 層ぶんの高さ
	uint sliceCount;   // 層数(比較サンプラでは帯の数)
	uint auxIndex;     // 追加の SRV(sRGB ビューの検査)
	uint pad0;
	float4 params;     // サンプル: (uvScale.xy, uvOffset.xy) / 比較: 帯ごとの参照深度
};

// 画素中心の正規化座標。
float2 PixelUv(uint2 p)
{
	return (float2(p) + 0.5) / float2(width, height);
}

float2 ScaledUv(uint2 p)
{
	return PixelUv(p) * params.xy + params.zw;
}

RWTexture2D<float4> Dst()
{
	DescriptorHandle<RWTexture2D<float4>> h = (DescriptorHandle<RWTexture2D<float4>>)dstIndex;
	return h;
}

SamplerState Smp()
{
	DescriptorHandle<SamplerState> h = (DescriptorHandle<SamplerState>)samplerIndex;
	return h;
}

// 2D のシード: R = x/(W-1)、G = y/(H-1)、B = 8 画素の市松、A = 1(UNORM 化は GPU の丸めに任せる)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenSeedOps(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height)
	{
		return;
	}
	// シードの書き込み先は srcIndex(cbuffer の約束。配列 / 3D のシードと同じ)。
	DescriptorHandle<RWTexture2D<float4>> h = (DescriptorHandle<RWTexture2D<float4>>)srcIndex;
	RWTexture2D<float4> o = h;
	const float checker = float(((id.x / 8) + (id.y / 8)) & 1);
	o[id.xy] = float4(float(id.x) / float(width - 1), float(id.y) / float(height - 1), checker, 1.0);
}

// 層 L のシード係数 t = (L+1)/S を掛けたランプ。2D 配列と 3D で同じ式。
float4 VolumeSeed(uint3 id)
{
	const float t = float(id.z + 1) / float(sliceCount);
	const float checker = float(((id.x / 8) + (id.y / 8)) & 1);
	return float4(float(id.x) / float(width - 1) * t, float(id.y) / float(height - 1) * t, checker * t, 1.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenSeedArray(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height || id.z >= sliceCount)
	{
		return;
	}
	DescriptorHandle<RWTexture2DArray<float4>> h = (DescriptorHandle<RWTexture2DArray<float4>>)srcIndex;
	RWTexture2DArray<float4> o = h;
	o[id] = VolumeSeed(id);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenSeed3D(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height || id.z >= sliceCount)
	{
		return;
	}
	DescriptorHandle<RWTexture3D<float4>> h = (DescriptorHandle<RWTexture3D<float4>>)srcIndex;
	RWTexture3D<float4> o = h;
	o[id] = VolumeSeed(id);
}

// 2D サンプル(sample_2d / sampler_filter_* / sampler_address_mode_*)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGolden2D(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height)
	{
		return;
	}
	DescriptorHandle<Texture2D<float4>> h = (DescriptorHandle<Texture2D<float4>>)srcIndex;
	Texture2D<float4> src = h;
	Dst()[id.xy] = src.SampleLevel(Smp(), ScaledUv(id.xy), 0);
}

// 2D 配列: 第 3 成分は層 index(正規化しない)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGolden2DArray(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height || id.z >= sliceCount)
	{
		return;
	}
	DescriptorHandle<Texture2DArray<float4>> h = (DescriptorHandle<Texture2DArray<float4>>)srcIndex;
	Texture2DArray<float4> src = h;
	Dst()[uint2(id.x, id.z * height + id.y)] = src.SampleLevel(Smp(), float3(ScaledUv(id.xy), float(id.z)), 0);
}

// 3D: w はスライス中心 (z+0.5)/depth(z 方向の重みが 0 になり、2D 配列と同じ画像になる)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGolden3D(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height || id.z >= sliceCount)
	{
		return;
	}
	DescriptorHandle<Texture3D<float4>> h = (DescriptorHandle<Texture3D<float4>>)srcIndex;
	Texture3D<float4> src = h;
	const float w = (float(id.z) + 0.5) / float(sliceCount);
	Dst()[uint2(id.x, id.z * height + id.y)] = src.SampleLevel(Smp(), float3(ScaledUv(id.xy), w), 0);
}

// (面, uv) → その面のそのテクセル中心へ戻る方向(D3D のキューブ面の基底。面順 +X,-X,+Y,-Y,+Z,-Z)。
float3 CubeDir(uint face, float2 uv)
{
	const float s = uv.x * 2.0 - 1.0;
	const float t = uv.y * 2.0 - 1.0;
	switch (face)
	{
	case 0:  return float3(1, -t, -s);
	case 1:  return float3(-1, -t, s);
	case 2:  return float3(s, 1, t);
	case 3:  return float3(s, -1, -t);
	case 4:  return float3(s, -t, 1);
	default: return float3(-s, -t, -1);
	}
}

// キューブ: 出力は面画像そのもの(1:1)になる。params は使わない。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenCube(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height || id.z >= 6)
	{
		return;
	}
	DescriptorHandle<TextureCube<float4>> h = (DescriptorHandle<TextureCube<float4>>)srcIndex;
	TextureCube<float4> src = h;
	Dst()[uint2(id.x, id.z * height + id.y)] = src.SampleLevel(Smp(), CubeDir(id.z, PixelUv(id.xy)), 0);
}

// Gather: テクセル p と p+1 の共有角 (p+1)/size を狙い、GatherRed の 4 値をそのまま RGBA へ書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenGather(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height)
	{
		return;
	}
	DescriptorHandle<Texture2D<float4>> h = (DescriptorHandle<Texture2D<float4>>)srcIndex;
	Texture2D<float4> src = h;
	Dst()[id.xy] = src.GatherRed(Smp(), (float2(id.xy) + 1.0) / float2(width, height));
}

// 深度だけを書く三角形(深度 0.25)。ピクセルシェーダは使わない。
[shader("vertex")]
float4 VsSampleGoldenDepthTriangle(uint id : SV_VertexID) : SV_Position
{
	const float2 p[3] = { float2(0.0, 0.7), float2(-0.6, -0.6), float2(0.6, -0.6) };
	return float4(p[id], 0.25, 1.0);
}

// 深度テクスチャ(D32 の R32F ビュー)をサンプルして .rrr へ複製する。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenDepth(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height)
	{
		return;
	}
	DescriptorHandle<Texture2D<float>> h = (DescriptorHandle<Texture2D<float>>)srcIndex;
	Texture2D<float> depth = h;
	const float d = depth.SampleLevel(Smp(), PixelUv(id.xy), 0);
	Dst()[id.xy] = float4(d, d, d, 1.0);
}

// 比較サンプラ: 画面を sliceCount 本の縦帯に割り、帯ごとの参照深度で SampleCmpLevelZero(結果は 0 か 1)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsSampleGoldenCmp(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= width || id.y >= height)
	{
		return;
	}
	DescriptorHandle<Texture2D<float>> th = (DescriptorHandle<Texture2D<float>>)srcIndex;
	DescriptorHandle<SamplerComparisonState> sh = (DescriptorHandle<SamplerComparisonState>)samplerIndex;
	Texture2D<float> depth = th;
	SamplerComparisonState cmp = sh;
	const uint band = min(id.x * sliceCount / width, sliceCount - 1);
	const float r = depth.SampleCmpLevelZero(cmp, PixelUv(id.xy), params[band]);
	Dst()[id.xy] = float4(r, r, r, 1.0);
}

// sRGB ビューの検査: (0,0) のテクセルを線形ビュー(srcIndex)と sRGB ビュー(auxIndex)で Load し、
// 出力の (0,0) と (1,0) へ書く。
[shader("compute")]
[numthreads(1, 1, 1)]
void CsSampleGoldenLoadViews(uint3 id : SV_DispatchThreadID)
{
	DescriptorHandle<Texture2D<float4>> linearHandle = (DescriptorHandle<Texture2D<float4>>)srcIndex;
	DescriptorHandle<Texture2D<float4>> srgbHandle = (DescriptorHandle<Texture2D<float4>>)auxIndex;
	Texture2D<float4> linearView = linearHandle;
	Texture2D<float4> srgbView = srgbHandle;
	Dst()[uint2(0, 0)] = linearView.Load(int3(0, 0, 0));
	Dst()[uint2(1, 0)] = srgbView.Load(int3(0, 0, 0));
}
// @thirdparty End - agfx
