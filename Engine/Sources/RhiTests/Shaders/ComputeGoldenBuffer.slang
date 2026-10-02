// @thirdparty Begin - agfx
// コンピュートのバッファ系テスト(アトミック・複数 dispatch・groupshared・RAW view・定数バッファ・UAV バリア)の場面は agfx の
// src/agfx/agfx_tests/tests/test_compute_atomics.cpp / test_compute_multi_dispatch_buffer.cpp /
// test_compute_shared_memory.cpp / test_buffer_view.cpp / test_buffer_view_constant.cpp / test_uav_barriers.cpp と
// data/tests/golden を基に組み直した(agfx のシェーダ本体は参照していない。テストの記述と golden のバイト列から式を組み直した)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

// GoldenBufferViewTest.cpp の BufferPush と一致させる(32 バイト)。
cbuffer ComputeGoldenBufferPush : register(b0)
{
	uint rwBuffer;     // RAW UAV(RWByteAddressBuffer)
	uint readBuffer;   // RAW SRV(ByteAddressBuffer)
	uint elementCount; // 要素数(アトミックではスレッド数)
	uint passIndex;    // 複数 dispatch の何回目か
	uint rwTexture;    // UAV バリアのテストのテクスチャ UAV
	uint width;
	uint height;
	uint pad0;
};

// ルート CBV(b1 = SetRootConstantBuffer(0, va))で渡す定数。CBV ディスクリプタ(bindless の constant view)ではない。
struct ComputeGoldenParameters
{
	uint elementCount;
	uint seed;
	uint multiplier;
	uint bias;
	float4 vector;
};
ConstantBuffer<ComputeGoldenParameters> gComputeGoldenParams : register(b1);

// 8 スロットへそれぞれ別のアトミック演算(Add / And / Or / Xor / Min / Max / Exchange / CompareExchange)。
// Min/Max は符号なし(uint の値・出力で呼ぶ)。符号付きで出るとシード 0xFFFFFFFF が最小のまま残り、golden と食い違う。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsGoldenAtomics(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= elementCount)
	{
		return;
	}
	RWByteAddressBuffer b = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	const uint t = tid.x;
	const uint bit = 1u << (t & 31u);
	uint o;
	b.InterlockedAdd(0, t + 1u, o);
	b.InterlockedAnd(4, ~bit, o);
	b.InterlockedOr(8, bit, o);
	b.InterlockedXor(12, bit, o);
	b.InterlockedMin(16, t + 1u, o);
	b.InterlockedMax(20, t + 1u, o);
	b.InterlockedExchange(24, 1u, o);
	b.InterlockedCompareExchange(28, 0u, 1u, o);
}

// v = v*2 + i + passIndex。4 回で 15i + 11(パス番号の重みが 2 冪で違うので、順序の入れ替え・抜けで値が変わる)。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsGoldenMultiDispatchBuffer(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= elementCount)
	{
		return;
	}
	RWByteAddressBuffer b = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	const uint v = b.Load(tid.x * 4u);
	b.Store(tid.x * 4u, v * 2u + tid.x + passIndex);
}

groupshared uint gComputeGoldenShared[64];

// グループ(64 要素)ごとに groupshared 経由で反転して書き、続けて同じ配列で合計を縮約して末尾へ書く。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsGoldenSharedMemory(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	ByteAddressBuffer src = (DescriptorHandle<ByteAddressBuffer>)readBuffer;
	RWByteAddressBuffer dst = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	const uint base = gid.x * 64u;
	gComputeGoldenShared[gi] = src.Load((base + gi) * 4u);
	GroupMemoryBarrierWithGroupSync();
	const uint r = gComputeGoldenShared[63u - gi]; // 他スレッドが書いた語を読む
	dst.Store((base + gi) * 4u, r);
	GroupMemoryBarrierWithGroupSync();
	gComputeGoldenShared[gi] = r;
	GroupMemoryBarrierWithGroupSync();
	for (uint s = 32u; s > 0u; s >>= 1u)
	{
		if (gi < s)
		{
			gComputeGoldenShared[gi] += gComputeGoldenShared[gi + s];
		}
		GroupMemoryBarrierWithGroupSync();
	}
	if (gi == 0u)
	{
		dst.Store((elementCount + gid.x) * 4u, gComputeGoldenShared[0]);
	}
}

// 前半: RAW UAV へ 0xA5000000 + 3i + 7 を書く。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsGoldenByteAddressWrite(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= elementCount)
	{
		return;
	}
	RWByteAddressBuffer rw = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	rw.Store(tid.x * 4u, 0xA5000000u + tid.x * 3u + 7u);
}

// 後半: 同じバッファの前半を RAW SRV から Load4 で読み、4 語の XOR を後半へ書く。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsGoldenByteAddressReadback(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= elementCount)
	{
		return;
	}
	ByteAddressBuffer ro = (DescriptorHandle<ByteAddressBuffer>)readBuffer;
	RWByteAddressBuffer rw = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	const uint4 v = ro.Load4((tid.x % (elementCount / 4u)) * 16u);
	rw.Store((elementCount + tid.x) * 4u, v.x ^ v.y ^ v.z ^ v.w);
}

// ルート CBV の定数から 2 語を作る。word1 は float4 の全成分と elementCount を使う(読む位置・型がずれると全語が化ける)。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsGoldenConstantBuffer(uint3 tid : SV_DispatchThreadID)
{
	const ComputeGoldenParameters p = gComputeGoldenParams;
	if (tid.x >= p.elementCount)
	{
		return;
	}
	RWByteAddressBuffer rw = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	const float4 v = p.vector;
	const uint w0 = p.seed + tid.x * p.multiplier + p.bias;
	const uint w1 = (uint((v.x + v.y + v.z + v.w) * 40.0) << 16u) | (p.elementCount - uint(v.z));
	rw.Store2(tid.x * 8u, uint2(w0, w1));
}

// UAV バリア往復 1: バッファの値 + 1 をテクスチャ全面へ書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsGoldenTextureFromBuffer(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height)
	{
		return;
	}
	RWByteAddressBuffer b = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	RWTexture2D<float4> t = (DescriptorHandle<RWTexture2D<float4>>)rwTexture;
	const float v = float(b.Load(0) + 1u);
	t[tid.xy] = float4(v, v, v, 1.0);
}

// UAV バリア往復 2: テクスチャ (0,0) の R + 1 をバッファへ書く(RGBA32F の typed UAV の読み)。
[shader("compute")]
[numthreads(1, 1, 1)]
void CsGoldenBufferFromTexture()
{
	RWByteAddressBuffer b = (DescriptorHandle<RWByteAddressBuffer>)rwBuffer;
	RWTexture2D<float4> t = (DescriptorHandle<RWTexture2D<float4>>)rwTexture;
	b.Store(0, uint(t[uint2(0, 0)].r) + 1u);
}
// @thirdparty End - agfx
