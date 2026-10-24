// @thirdparty Begin - agfx
// コンピュートのテクスチャ系テスト(書き込み・Load・2D 配列・3D・HDR・複数 dispatch の累積)の場面は agfx の
// src/agfx/agfx_tests/tests/test_compute_texture_*.cpp / test_compute_multi_dispatch_texture.cpp /
// test_write_hdr_texture.cpp / queue_handoff_common.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。テストの記述と golden の画素から式を組み直した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

// GoldenComputeTest.cpp の TexturePush と一致させる(32 バイト)。
cbuffer ComputeGoldenPush : register(b0)
{
	uint source;      // 読み取り側(SRV)。使わないエントリもある
	uint destination; // 書き込み側(UAV)
	uint width;
	uint height;
	uint sliceCount;  // 2D 配列のレイヤ数 / 3D の深度
	uint passIndex;   // 複数 dispatch の何回目か
	uint pad0;
	uint pad1;
};

// 8x8 のチェッカー((0,0) のマスは 0)。
float ComputeGoldenChecker(uint2 p)
{
	return ((((p.x >> 3) + (p.y >> 3)) & 1u) != 0u) ? 1.0 : 0.0;
}

// R = x/(w-1)、G = y/(h-1)、B = チェッカー、A = 1。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenTextureWrite(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	RWTexture2D<float4> dst = (DescriptorHandle<RWTexture2D<float4>>)destination;
	dst[tid.xy] = float4(float(tid.x) / float(width - 1u), float(tid.y) / float(height - 1u), ComputeGoldenChecker(tid.xy), 1.0);
}

// SRV をサンプラ無しで Load し、X を鏡映して .gbra に並べ替えて書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenTextureLoad(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	Texture2D<float4> src = (DescriptorHandle<Texture2D<float4>>)source;
	RWTexture2D<float4> dst = (DescriptorHandle<RWTexture2D<float4>>)destination;
	const float4 c = src.Load(int3(int(width - 1u - tid.x), int(tid.y), 0));
	dst[tid.xy] = c.gbra;
}

// レイヤ/深度 z の画素: 書き込みパターンを tint = (z+1)/sliceCount で暗くする(掛ける順序は golden と合わせてある)。
float4 ComputeGoldenVolumeTexel(uint3 p)
{
	const float tint = float(p.z + 1u) / float(sliceCount);
	const float3 base = float3(float(p.x) / float(width - 1u), float(p.y) / float(height - 1u), ComputeGoldenChecker(p.xy));
	return float4(base * tint, 1.0);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenWriteArray(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height || tid.z >= sliceCount)
	{
		return;
	}
	RWTexture2DArray<float4> dst = (DescriptorHandle<RWTexture2DArray<float4>>)destination;
	dst[tid] = ComputeGoldenVolumeTexel(tid);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenWrite3D(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height || tid.z >= sliceCount)
	{
		return;
	}
	RWTexture3D<float4> dst = (DescriptorHandle<RWTexture3D<float4>>)destination;
	dst[tid] = ComputeGoldenVolumeTexel(tid);
}

// 2D 配列の SRV を Load し、X とレイヤを反転して .gbra で書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenLoadArray(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height || tid.z >= sliceCount)
	{
		return;
	}
	Texture2DArray<float4> src = (DescriptorHandle<Texture2DArray<float4>>)source;
	RWTexture2DArray<float4> dst = (DescriptorHandle<RWTexture2DArray<float4>>)destination;
	const float4 c = src.Load(int4(int(width - 1u - tid.x), int(tid.y), int(sliceCount - 1u - tid.z), 0));
	dst[tid] = c.gbra;
}

// 3D の SRV を Load し、X と深度を反転して .gbra で書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenLoad3D(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height || tid.z >= sliceCount)
	{
		return;
	}
	Texture3D<float4> src = (DescriptorHandle<Texture3D<float4>>)source;
	RWTexture3D<float4> dst = (DescriptorHandle<RWTexture3D<float4>>)destination;
	const float4 c = src.Load(int4(int(width - 1u - tid.x), int(tid.y), int(sliceCount - 1u - tid.z), 0));
	dst[tid] = c.gbra;
}

// HDR(RGBA32F): R = 1 + 8x/(w-1)、G = 1 + 8y/(h-1)、B = チェッカーで 9 / 1。全成分が 1 を超えうる(UNORM なら飽和する値)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenWriteHdr(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	RWTexture2D<float4> dst = (DescriptorHandle<RWTexture2D<float4>>)destination;
	const float r = 1.0 + 8.0 * (float(tid.x) / float(width - 1u));
	const float g = 1.0 + 8.0 * (float(tid.y) / float(height - 1u));
	const float b = ComputeGoldenChecker(tid.xy) > 0.5 ? 9.0 : 1.0;
	dst[tid.xy] = float4(r, g, b, 1.0);
}

// 前の dispatch の値(UNORM8 で量子化済み)を半分にし、uv と 1 に重み (passIndex+1)/8 を掛けて足す。
// 4 回の順序・回数・バリアのどれが崩れても値が変わる。RGBA8 の typed UAV の読み(RWTexture2D<float4> の load)を使う。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenMultiDispatchTexture(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	RWTexture2D<float4> t = (DescriptorHandle<RWTexture2D<float4>>)destination;
	const float2 uv = (float2(tid.xy) + 0.5) / float2(float(width), float(height));
	const float w = float(passIndex + 1u) * 0.125;
	const float4 c = t[tid.xy];
	t[tid.xy] = float4(c.rgb * 0.5 + float3(uv, 1.0) * w, 1.0);
}
// @thirdparty End - agfx
