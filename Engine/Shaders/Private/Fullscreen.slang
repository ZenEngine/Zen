// フルスクリーン三角形 VS + オフスクリーン color を backbuffer へ 1:1 コピーする合成 PS。
// bindless は DescriptorHandle 規約(ResourceDescriptorHeap 直書きは Slang で未定義)。
// 1:1 コピーなのでサンプラ不要(SV_Position のピクセル座標で Load)。

struct VsOut
{
	float4 position : SV_Position;
	float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsFullscreen(uint id : SV_VertexID)
{
	const float2 uv = float2((id << 1) & 2, id & 2);
	VsOut output;
	output.uv = uv;
	output.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
	return output;
}

// b0: ルート32bit定数。C++ の合成 push 定数(offscreen color の SRV index)と一致させること。
cbuffer CompositePushConstants : register(b0)
{
	uint gSourceTextureIndex;
};

[shader("pixel")]
float4 PsComposite(VsOut input) : SV_Target0
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)gSourceTextureIndex;
	Texture2D<float4> source = handle;
	const int2 pixel = int2(input.position.xy); // backbuffer と同寸 → 1:1
	return source.Load(int3(pixel, 0));
}
