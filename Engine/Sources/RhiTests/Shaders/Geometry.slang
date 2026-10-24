// グラフィックスパイプライン系テストのシェーダ。複数エントリを1ファイルに持つ。
// bindlessは DescriptorHandle<T>(SM6.6のResourceDescriptorHeapに落ちる)。

cbuffer Push : register(b0)
{
	uint vbIndex;     // 頂点プリング用バッファのbindlessインデックス
	uint vbOffset;
	float4 pushColor; // PushColor系で使う色
	uint discardWidth;
};

struct ColorVsOut
{
	float4 pos : SV_Position;
	float4 color : COLOR0;
};

// SV_VertexIDから中央三角形を生成し、頂点カラーを補間する。
[shader("vertex")]
ColorVsOut VsColor(uint id : SV_VertexID)
{
	const float2 positions[3] = { float2(0.0, 0.6), float2(-0.6, -0.6), float2(0.6, -0.6) };
	const float3 colors[3] = { float3(1, 0, 0), float3(0, 1, 0), float3(0, 0, 1) };
	ColorVsOut o;
	o.pos = float4(positions[id], 0.0, 1.0);
	o.color = float4(colors[id], 1.0);
	return o;
}

[shader("pixel")]
float4 PsColor(ColorVsOut i) : SV_Target0
{
	return i.color;
}

// 頂点プリング: bindless ByteAddressBufferから頂点(float2 pos + float4 color = 24B)を読む。
[shader("vertex")]
ColorVsOut VsPull(uint id : SV_VertexID)
{
	DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)vbIndex;
	ByteAddressBuffer vertices = handle;
	const uint base = vbOffset + id * 24;
	const float2 pos = asfloat(vertices.Load2(base));
	const float4 col = asfloat(vertices.Load4(base + 8));
	ColorVsOut o;
	o.pos = float4(pos, 0.0, 1.0);
	o.color = col;
	return o;
}

// インスタンシング: SV_InstanceIDで左右に三角形を配置し、インスタンスごとに色を変える。
[shader("vertex")]
ColorVsOut VsInstanced(uint id : SV_VertexID, uint instance : SV_InstanceID)
{
	const float2 positions[3] = { float2(0.0, 0.4), float2(-0.3, -0.4), float2(0.3, -0.4) };
	const float xOffset = (instance == 0) ? -0.4 : 0.4;
	ColorVsOut o;
	o.pos = float4(positions[id] + float2(xOffset, 0.0), 0.0, 1.0);
	o.color = (instance == 0) ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1);
	return o;
}

// ルート定数の色をPSへ渡すだけ(push constants検証)。
struct FullVsOut
{
	float4 pos : SV_Position;
	float2 uv : TEXCOORD0;
};

[shader("vertex")]
FullVsOut VsFullscreen(uint id : SV_VertexID)
{
	const float2 uv = float2((id << 1) & 2, id & 2);
	FullVsOut o;
	o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0.0, 1.0);
	o.uv = uv;
	return o;
}

[shader("vertex")]
FullVsOut VsFullscreenNear(uint id : SV_VertexID)
{
	FullVsOut o = VsFullscreen(id);
	o.pos.z = 0.75;
	return o;
}

[shader("vertex")]
FullVsOut VsFullscreenFar(uint id : SV_VertexID)
{
	FullVsOut o = VsFullscreen(id);
	o.pos.z = 0.25;
	return o;
}

[shader("pixel")]
float4 PsPushColor(FullVsOut i) : SV_Target0
{
	return pushColor;
}

// アルファブレンド検証: 半透明の赤を返す。
[shader("pixel")]
float4 PsAlpha(FullVsOut i) : SV_Target0
{
	return float4(1.0, 0.0, 0.0, 0.5);
}

// discard検証: 左半分を捨てる。
[shader("pixel")]
float4 PsDiscard(FullVsOut i) : SV_Target0
{
	if (i.pos.x < (float)discardWidth * 0.5)
	{
		discard;
	}
	return float4(1.0, 1.0, 1.0, 1.0);
}

struct MrtOut
{
	float4 target0 : SV_Target0;
	float4 target1 : SV_Target1;
};

[shader("pixel")]
MrtOut PsMrt(FullVsOut i)
{
	MrtOut o;
	o.target0 = float4(1.0, 0.0, 0.0, 1.0);
	o.target1 = float4(0.0, 0.0, 1.0, 1.0);
	return o;
}

[shader("pixel")]
MrtOut PsMrtAlpha(FullVsOut i)
{
	MrtOut o;
	o.target0 = float4(1.0, 0.0, 0.0, 0.5);
	o.target1 = float4(1.0, 0.0, 0.0, 0.5);
	return o;
}
