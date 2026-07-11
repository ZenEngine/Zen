// ゲームUI(ZnUiCore の UiDrawList)描画シェーダ (SM6.6 bindless / vertex pulling)
//
// エンジンのグローバルルートシグネチャ前提:
//   b0 = ルート定数(PushConstants)、s2 = 静的サンプラーLinearClamp
//   SRVはResourceDescriptorHeapで直接インデックスする。
// 頂点は UiVertex(float2 pos, float2 uv, u32 col = 20バイト)。
// textureIndex == 0xFFFFFFFF は「テクスチャ無し」(頂点カラーのみ=単色/角丸)。
//
// コンパイル: CompileShaders.bat を実行(dxcでDXILヘッダを生成する)。

cbuffer PushConstants : register(b0)
{
	float2 scale;
	float2 translate;
	uint vertexBufferIndex;  // トランジェントチャンクのByteAddressBufferインデックス
	uint vertexOffsetBytes;  // チャンク内の頂点先頭オフセット
	uint textureIndex;       // bindless SRVインデックス(0xFFFFFFFF=なし)
	uint padding;
};

SamplerState linearClampSampler : register(s2);

struct VsOutput
{
	float4 position : SV_Position;
	float4 color : COLOR0;
	float2 uv : TEXCOORD0;
};

VsOutput VsMain(uint vertexId : SV_VertexID)
{
	ByteAddressBuffer vertices = ResourceDescriptorHeap[vertexBufferIndex];
	const uint byteOffset = vertexOffsetBytes + vertexId * 20;
	const float2 pos = asfloat(vertices.Load2(byteOffset));
	const float2 uv = asfloat(vertices.Load2(byteOffset + 8));
	const uint col = vertices.Load(byteOffset + 16);

	VsOutput output;
	output.position = float4(pos * scale + translate, 0.0, 1.0);
	output.color = float4(
		(col >> 0) & 0xFF,
		(col >> 8) & 0xFF,
		(col >> 16) & 0xFF,
		(col >> 24) & 0xFF) / 255.0;
	output.uv = uv;
	return output;
}

float4 PsMain(VsOutput input) : SV_Target0
{
	float4 texel = float4(1.0, 1.0, 1.0, 1.0);
	if (textureIndex != 0xFFFFFFFFu)
	{
		Texture2D<float4> texture = ResourceDescriptorHeap[textureIndex];
		texel = texture.Sample(linearClampSampler, input.uv);
	}
	return input.color * texel;
}
