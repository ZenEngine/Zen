// コンピュート系テストのシェーダ。

cbuffer Push : register(b0)
{
	uint uavIndex;
	uint srvIndex;
	uint width;
	uint height;
	uint arrayLayer;
	uint addValue;
};

// 2D UAVテクスチャへグラデーションを書く。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsWrite2D(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height) return;
	DescriptorHandle<RWTexture2D<float4>> handle = (DescriptorHandle<RWTexture2D<float4>>)uavIndex;
	RWTexture2D<float4> output = handle;
	output[tid.xy] = float4((float)tid.x / width, (float)tid.y / height, 0.0, 1.0);
}

// 2D配列テクスチャの指定レイヤーへ単色を書く(レイヤーごとに色を変える)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsWrite2DArray(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height) return;
	DescriptorHandle<RWTexture2DArray<float4>> handle = (DescriptorHandle<RWTexture2DArray<float4>>)uavIndex;
	RWTexture2DArray<float4> output = handle;
	const float c = (arrayLayer == 0) ? 1.0 : 0.0;
	output[uint3(tid.xy, arrayLayer)] = float4(c, 1.0 - c, 0.0, 1.0);
}

// SRVテクスチャを読み、色を反転してUAVへ書く(compute内のSRV load + UAV write)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsTextureLoad(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height) return;
	DescriptorHandle<Texture2D<float4>> srvHandle = (DescriptorHandle<Texture2D<float4>>)srvIndex;
	Texture2D<float4> input = srvHandle;
	DescriptorHandle<RWTexture2D<float4>> uavHandle = (DescriptorHandle<RWTexture2D<float4>>)uavIndex;
	RWTexture2D<float4> output = uavHandle;
	const float4 c = input.Load(int3(tid.xy, 0));
	output[tid.xy] = float4(1.0 - c.rgb, 1.0);
}

// RWByteAddressBufferの先頭4バイトへ全スレッドからInterlockedAdd(アトミック検証)。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsAtomics(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width) return;
	DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
	RWByteAddressBuffer buffer = handle;
	uint original;
	buffer.InterlockedAdd(0, addValue, original);
}

// 64bitアトミック検証(SWラスタが depth<<32|payload の InterlockedMax64 を使う前提機能)。
// 各スレッドが ((uint64)tid.x << 32) | tid.x を先頭8バイトへ InterlockedMax64。上位/下位32bit両方を
// 使うので、真の64bitアトミックでないと結果が壊れる。結果 = ((width-1)<<32)|(width-1) のはず。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsAtomicMax64(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width) return;
	DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
	RWByteAddressBuffer buffer = handle;
	uint64_t value = ((uint64_t)tid.x << 32) | (uint64_t)tid.x;
	uint64_t original;
	buffer.InterlockedMax64(0, value, original);
}

// round() / floor(x+0.5) の実機丸め挙動プローブ(SW ラスタの固定小数点スナップが HW ラスタと一致する
// 丸め規則の検証用)。入力値はバッファから読む(即値だとコンパイラ定数畳み込みでホスト側の丸めを測ってしまう)。
// レイアウト: [0, width*4) = 入力 float、[width*4, 2*width*4) = round(v)、[2*width*4, 3*width*4) = floor(v+0.5)。
[shader("compute")]
[numthreads(64, 1, 1)]
void CsRoundProbe(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width) return;
	DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
	RWByteAddressBuffer buffer = handle;
	const float v = asfloat(buffer.Load(tid.x * 4));
	buffer.Store((width + tid.x) * 4, asuint(round(v)));
	buffer.Store((2 * width + tid.x) * 4, asuint(floor(v + 0.5)));
}

// キューブの6面それぞれへ面番号の色(r = (face+1)/8)を書く(TextureCubeビュー検証用)。Dispatch z=6。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsWriteCubeFaces(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= width || tid.y >= height) return;
	DescriptorHandle<RWTexture2DArray<float4>> handle = (DescriptorHandle<RWTexture2DArray<float4>>)uavIndex;
	RWTexture2DArray<float4> output = handle;
	output[tid] = float4(float(tid.z + 1) / 8.0, 0.0, 0.0, 1.0);
}
