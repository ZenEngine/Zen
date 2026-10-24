// @thirdparty Begin - agfx
// メモリエイリアシングの場面は agfx の src/agfx/agfx_tests/tests/test_aliasing.cpp と data/tests/golden を基に組み直した
// (agfx のシェーダ本体は参照していない。phase ごとの模様は「3 phase の合計が golden になる」式として再構成したもの)。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE

// index はすべて push 定数由来(ドロー単位で一様)なので nonuniform は不要。
cbuffer AliasPushConstants : register(b0)
{
	uint aliasTexture;    // RWTexture2D<float4>(R32G32B32A32_Float)の UAV
	uint aliasBuffer;     // RWByteAddressBuffer(テクセルごとに uint 1 個)の UAV
	uint aliasWidth;
	uint aliasHeight;
	uint aliasPattern;    // 0,1,2 = 一時テクスチャの phase / 3 = 定数 99.0(ハザード検査)
	uint aliasIterations; // 長い書き込みのループ回数(ハザード検査)
};

// phase p の模様: s = x + y として v = s*(p+2) + (s&1)*(p+6)。3 phase の合計 = 9s + 21(s&1)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsAliasPattern(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= aliasWidth || tid.y >= aliasHeight) return;
	RWTexture2D<float4> tex = (DescriptorHandle<RWTexture2D<float4>>)aliasTexture;
	float v;
	if (aliasPattern == 3)
	{
		v = 99.0;
	}
	else
	{
		const uint s = tid.x + tid.y;
		v = float(s * (aliasPattern + 2) + (s & 1) * (aliasPattern + 6));
	}
	tex[tid.xy] = float4(v, v, v, v);
}

// acc[y*width+x] += uint(tex.r)。テクセルごとに担当スレッドは 1 つなのでアトミックは要らない
// (dispatch 間の順序はホスト側の UAV バリアで取る)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsAliasAccumulate(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= aliasWidth || tid.y >= aliasHeight) return;
	RWTexture2D<float4> tex = (DescriptorHandle<RWTexture2D<float4>>)aliasTexture;
	RWByteAddressBuffer acc = (DescriptorHandle<RWByteAddressBuffer>)aliasBuffer;
	const uint address = (tid.y * aliasWidth + tid.x) * 4;
	acc.Store(address, acc.Load(address) + uint(tex[tid.xy].r));
}

// 出ていく側のエイリアスへわざと長く書き続ける(値は [1000, 1001) に留まり、99.0 にはならない)。
[shader("compute")]
[numthreads(8, 8, 1)]
void CsAliasLongWrite(uint3 tid : SV_DispatchThreadID)
{
	if (tid.x >= aliasWidth || tid.y >= aliasHeight) return;
	RWTexture2D<float4> tex = (DescriptorHandle<RWTexture2D<float4>>)aliasTexture;
	float v = float(tid.x + tid.y * aliasWidth);
	for (uint i = 0; i < aliasIterations; ++i)
	{
		v = frac(v * 1.0001 + 0.37) + 1000.0;
		tex[tid.xy] = float4(v, v, v, v);
	}
}
// @thirdparty End - agfx
