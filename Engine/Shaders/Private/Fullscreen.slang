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

// パス定数(b2)。C++ は生成ミラー(.g.h の gCompositeConstantsCB)を充填し SetPassConstants で供給する。
struct CompositePassConstants
{
	uint sourceTextureIndex; // offscreen color の SRV
	uint pad0;               // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
	uint pad1;
	uint pad2;
};
ConstantBuffer<CompositePassConstants> gCompositeConstants : register(b2);

[shader("pixel")]
float4 PsComposite(VsOut input) : SV_Target0
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)gCompositeConstants.sourceTextureIndex;
	Texture2D<float4> source = handle;
	const int2 pixel = int2(input.position.xy); // backbuffer と同寸 → 1:1
	return source.Load(int3(pixel, 0));
}
