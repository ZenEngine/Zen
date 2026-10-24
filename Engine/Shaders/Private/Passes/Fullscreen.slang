// フルスクリーン三角形 VS + オフスクリーン color を backbuffer の合成先矩形へ 1:1 コピーする合成 PS。
// bindless は DescriptorHandle 規約(ResourceDescriptorHeap 直書きは Slang で未定義)。
// 1:1 コピーなのでサンプラ不要(SV_Position から矩形原点を引いた source ローカル座標で Load)。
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
	int destOriginX;         // 合成先矩形の左上(backbuffer px)。0,0 = 全面 1:1
	int destOriginY;
};
ConstantBuffer<CompositePassConstants> gCompositeConstants : register(b2);

[shader("pixel")]
float4 PsComposite(FullscreenVsOut input) : SV_Target0
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)gCompositeConstants.sourceTextureIndex;
	Texture2D<float4> source = handle;
	// SV_Position は backbuffer ピクセル座標。矩形原点を引いて source(矩形と同寸)ローカルへ。
	const int2 pixel = int2(input.position.xy) - int2(gCompositeConstants.destOriginX, gCompositeConstants.destOriginY);
	return source.Load(int3(pixel, 0));
}
