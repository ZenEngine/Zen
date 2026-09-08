// サンプリング/バッファビュー系テストのシェーダ。フルスクリーン三角形で出力する。

cbuffer Push : register(b0)
{
	uint texIndex;       // サンプル対象 or バッファのbindlessインデックス
	uint samplerSelect;  // 0=LinearClamp(s2), 1=PointClamp(s0), 2=LinearWrap(s3)
};

// b1の定数バッファスロット(CommandContext::SetShaderConstantBuffer(0)で設定)。
struct ViewConstants { float4 color; };
ConstantBuffer<ViewConstants> gView : register(b1);

SamplerState gPointClamp : register(s0);
SamplerState gLinearClamp : register(s2);
SamplerState gLinearWrap : register(s3);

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

// 2Dテクスチャをサンプル(サンプラーをsamplerSelectで切り替え)。
[shader("pixel")]
float4 PsSample2D(FullVsOut i) : SV_Target0
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)texIndex;
	Texture2D<float4> texture = handle;
	if (samplerSelect == 1) return texture.Sample(gPointClamp, i.uv);
	if (samplerSelect == 2) return texture.Sample(gLinearWrap, i.uv * 2.0); // wrap確認用に2倍UV
	return texture.Sample(gLinearClamp, i.uv);
}

// 動的サンプラ: samplerSelect を bindless サンプラヒープの index として使う(Device::CreateSampler の検証)。
// UV を 2 倍にして、アドレスモード(Clamp/Wrap)の違いが出力に現れるようにする。
[shader("pixel")]
float4 PsSample2DHeapSampler(FullVsOut i) : SV_Target0
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)texIndex;
	Texture2D<float4> texture = handle;
	DescriptorHandle<SamplerState> samplerHandle = (DescriptorHandle<SamplerState>)samplerSelect;
	SamplerState dynamicSampler = samplerHandle;
	return texture.Sample(dynamicSampler, i.uv * 2.0);
}

// 3Dテクスチャを中央スライスでサンプル。
[shader("pixel")]
float4 PsSample3D(FullVsOut i) : SV_Target0
{
	DescriptorHandle<Texture3D<float4>> handle = (DescriptorHandle<Texture3D<float4>>)texIndex;
	Texture3D<float4> texture = handle;
	return texture.Sample(gLinearClamp, float3(i.uv, 0.5));
}

// ルートCBV(b1)の色をそのまま出力(constant buffer view検証)。
[shader("pixel")]
float4 PsConstantColor(FullVsOut i) : SV_Target0
{
	return gView.color;
}

// bindless ByteAddressBufferから色(float4)を読んで出力(buffer view検証)。
[shader("pixel")]
float4 PsByteAddress(FullVsOut i) : SV_Target0
{
	DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)texIndex;
	ByteAddressBuffer buffer = handle;
	return asfloat(buffer.Load4(0));
}

// TextureCubeビューの検証。uv.xで画面を6縦帯に割り、各帯で±X/±Y/±Z(D3D面順)方向をサンプルする。
[shader("pixel")]
float4 PsSampleCube(FullVsOut i) : SV_Target0
{
	DescriptorHandle<TextureCube<float4>> handle = (DescriptorHandle<TextureCube<float4>>)texIndex;
	TextureCube<float4> texture = handle;
	const uint face = min(uint(i.uv.x * 6.0), 5u);
	float3 dir;
	switch (face)
	{
	case 0: dir = float3(1, 0, 0); break;
	case 1: dir = float3(-1, 0, 0); break;
	case 2: dir = float3(0, 1, 0); break;
	case 3: dir = float3(0, -1, 0); break;
	case 4: dir = float3(0, 0, 1); break;
	default: dir = float3(0, 0, -1); break;
	}
	return texture.Sample(gLinearClamp, dir);
}
