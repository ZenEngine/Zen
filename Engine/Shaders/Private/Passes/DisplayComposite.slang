// 表示側の合成と符号化(HDR 表示)。設計 = Docs/Design/HdrOutput.md §6。C++ は DisplayCompositor(Renderer)。
//  - PsCompositeHdr : viewport の出力(HDR シーン + その上の SDR の層)を窓の合成先(RGBA16F・表示リニア)の矩形へ書く。
//  - PsDisplayEncode: 窓の合成先 + UI の層 → バックバッファ(scRGB = R16G16B16A16_Float / HDR10 = R10G10B10A2 + PQ)。
//  - PsSdrResolve   : 撮影(viewport capture・スクリーンショット)用の SDR 画像(B8G8R8A8・sRGB)。紙白を 1.0 にして飽和。
//
// 単位: 表示リニア = 1.0 が 100 nits・Rec.709 原色(Core.Color の kDisplayReferenceNits)。
// SDR の層(FinalColor・UI)は sRGB 符号化の premultiplied α(One/InvSrcAlpha で積んだ結果)。リニアへ戻すときは
// α で割って符号化を外し、紙白の明るさを掛けてから α で混ぜる(リニアで合成 = 半透明の見え方は SDR とわずかに異なる)。
import ZnShaders.Core.Color;
import ZnShaders.Core.FullscreenTriangle;

// パス定数(b2)。C++ は生成ミラー(.g.h の gDisplayCompositeConstantsCB)を充填し SetPassConstants で供給する。
struct DisplayCompositeConstants
{
	uint hdrIndex;        // HDR(表示リニア)の SRV。0xFFFFFFFF = 無し
	uint sdrIndex;        // SDR の層(sRGB・premultiplied α)の SRV。0xFFFFFFFF = 無し
	int destOriginX;      // 書き込み先矩形の左上(px)。入力は矩形と同寸で、SV_Position から引いてローカル座標にする
	int destOriginY;
	uint encodeMode;      // PsDisplayEncode: 1 = scRGB / 2 = HDR10(PQ)
	float paperWhiteScale; // 紙白 / 100 nits(SDR の 1.0 を表示リニアへ載せる倍率)
	uint sdrIsOverlay;    // 1 = SDR の層は HDR の上に重ねる層(α を使う)/ 0 = 不透明の SDR 画像(α を無視)
	uint pad0;
};
ConstantBuffer<DisplayCompositeConstants> gDisplayCompositeConstants : register(b2);

static const uint kInvalidIndex = 0xFFFFFFFF;
static const uint kEncodeScRgb = 1;
static const uint kEncodeHdr10 = 2;

[shader("vertex")]
FullscreenVsOut VsDisplayComposite(uint id : SV_VertexID)
{
	return MakeFullscreenTriangleVertex(id);
}

int2 LocalPixel(FullscreenVsOut input)
{
	return int2(input.position.xy) - int2(gDisplayCompositeConstants.destOriginX, gDisplayCompositeConstants.destOriginY);
}

float4 LoadTexel(uint index, int2 pixel)
{
	DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)index;
	Texture2D<float4> texture = handle;
	return texture.Load(int3(pixel, 0));
}

// SDR の層(sRGB・premultiplied α)を表示リニアの base の上へ重ねる。
float3 OverSdrLinear(float4 sdr, float3 base, float paperWhiteScale)
{
	const float a = saturate(sdr.a);
	const float3 straight = a > 0.0 ? saturate(sdr.rgb / a) : float3(0.0, 0.0, 0.0);
	const float3 linearColor = SrgbToLinear(straight) * paperWhiteScale;
	return linearColor * a + base * (1.0 - a);
}

[shader("pixel")]
float4 PsCompositeHdr(FullscreenVsOut input) : SV_Target0
{
	const int2 pixel = LocalPixel(input);
	const uint hdrIndex = gDisplayCompositeConstants.hdrIndex;
	const float3 base = hdrIndex != kInvalidIndex ? LoadTexel(hdrIndex, pixel).rgb : float3(0.0, 0.0, 0.0);
	float4 sdr = LoadTexel(gDisplayCompositeConstants.sdrIndex, pixel);
	if (gDisplayCompositeConstants.sdrIsOverlay == 0)
	{
		sdr.a = 1.0; // 不透明の SDR 画像(置き換え表示・HDR を出さないパイプライン)
	}
	return float4(OverSdrLinear(sdr, base, gDisplayCompositeConstants.paperWhiteScale), 1.0);
}

[shader("pixel")]
float4 PsDisplayEncode(FullscreenVsOut input) : SV_Target0
{
	const int2 pixel = LocalPixel(input);
	float3 display = LoadTexel(gDisplayCompositeConstants.hdrIndex, pixel).rgb;
	if (gDisplayCompositeConstants.sdrIndex != kInvalidIndex)
	{
		display = OverSdrLinear(LoadTexel(gDisplayCompositeConstants.sdrIndex, pixel), display,
			gDisplayCompositeConstants.paperWhiteScale);
	}
	if (gDisplayCompositeConstants.encodeMode == kEncodeHdr10)
	{
		// Rec.709 → Rec.2020(負の成分 = Rec.709 の外の色はここで正に戻る)→ nits → PQ。
		const float3 nits = max(Rec709ToRec2020(display), 0.0) * kDisplayReferenceNits;
		return float4(NitsToPq(nits), 1.0);
	}
	// scRGB: リニア Rec.709・1.0 = 80 nits。負の値・1 超はそのまま運ぶ(DWM が表示の色域・輝度へ写す)。
	return float4(display * (kDisplayReferenceNits / kScRgbReferenceNits), 1.0);
}

[shader("pixel")]
float4 PsSdrResolve(FullscreenVsOut input) : SV_Target0
{
	const int2 pixel = LocalPixel(input);
	const uint hdrIndex = gDisplayCompositeConstants.hdrIndex;
	const uint sdrIndex = gDisplayCompositeConstants.sdrIndex;
	// HDR は紙白を 1.0 にして飽和(紙白より明るい所は白に潰れる。撮影は SDR の 8bit で固定 = HdrOutput.md §7)。
	float3 color = hdrIndex != kInvalidIndex
		? LinearToSrgb(saturate(LoadTexel(hdrIndex, pixel).rgb / gDisplayCompositeConstants.paperWhiteScale))
		: float3(0.0, 0.0, 0.0);
	if (sdrIndex != kInvalidIndex)
	{
		const float4 sdr = LoadTexel(sdrIndex, pixel);
		// sRGB 符号化のまま premultiplied で重ねる(SDR 表示の合成と同じ空間)。
		color = (gDisplayCompositeConstants.sdrIsOverlay != 0 && hdrIndex != kInvalidIndex)
			? sdr.rgb + color * (1.0 - saturate(sdr.a))
			: sdr.rgb;
	}
	return float4(color, 1.0);
}
