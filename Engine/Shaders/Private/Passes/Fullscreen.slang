// フルスクリーン三角形 VS + オフスクリーン color を backbuffer へ 1:1 コピーする合成 PS。
// bindless は DescriptorHandle 規約(ResourceDescriptorHeap 直書きは Slang で未定義)。
// 1:1 コピーなのでサンプラ不要(SV_Position のピクセル座標で Load)。
import ZnShaders.Core.FullscreenTriangle;

[shader("vertex")]
FullscreenVsOut VsFullscreen(uint id : SV_VertexID)
{
	return MakeFullscreenTriangleVertex(id);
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
float4 PsComposite(FullscreenVsOut input) : SV_Target0
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)gCompositeConstants.sourceTextureIndex;
	Texture2D<float4> source = handle;
	const int2 pixel = int2(input.position.xy); // backbuffer と同寸 → 1:1
	return source.Load(int3(pixel, 0));
}
