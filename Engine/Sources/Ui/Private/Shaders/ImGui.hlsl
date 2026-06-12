// ImGui描画シェーダ (SM6.6 bindless / vertex pulling)
//
// エンジンのグローバルルートシグネチャ前提:
//   b0 = ルート定数(PushConstants)、s2 = 静的サンプラーLinearClamp
//   SRVはResourceDescriptorHeapで直接インデックスする。
//
// コンパイル: CompileShaders.bat を実行(dxcでDXILヘッダを生成する)。

cbuffer PushConstants : register(b0)
{
	float2 scale;
	float2 translate;
	uint vertexBufferIndex;  // トランジェントチャンクのByteAddressBufferインデックス
	uint vertexOffsetBytes;  // チャンク内の頂点先頭オフセット
	uint textureIndex;       // bindless SRVインデックス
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
	// ImDrawVert: float2 pos, float2 uv, u32 col (20バイト)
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
	Texture2D<float4> texture = ResourceDescriptorHeap[textureIndex];
	return input.color * texture.Sample(linearClampSampler, input.uv);
}
