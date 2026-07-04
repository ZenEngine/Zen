// バッファ可視化のフルスクリーンパス(デバッグ用)。G-Buffer / SSAO / HDR シーンカラー等を
// モードに応じて表示用 LDR へ変換する。切り替えはコンソール変数 r.DebugView(C++ DebugViewPass)。
// bindless なので可視化対象ごとのシェーダバリアントは不要(SRV インデックスの差し替えのみ)。

// モード値。C++ 側 DebugViewMode(Renderer/Private/DebugViewPass.h)と一致させること。
static const uint kDebugViewAlbedo = 1;
static const uint kDebugViewNormal = 2;
static const uint kDebugViewRoughness = 3;
static const uint kDebugViewMetallic = 4;
static const uint kDebugViewDepth = 5;
static const uint kDebugViewSsao = 6;
static const uint kDebugViewSceneColorHdr = 7;

// パス定数(b2)。C++ は生成ミラー(.g.h の gDebugViewConstantsCB)を充填し SetPassConstants で供給する。
struct DebugViewPassConstants
{
    uint mode;            // kDebugView*(0 = None はパス自体が積まれない)
    uint albedoIndex;     // G-Buffer0(RGBA8 albedo)の SRV
    uint normalIndex;     // G-Buffer1(RG16F oct 法線)の SRV
    uint rmIndex;         // G-Buffer2(RG8 roughness/metallic)の SRV
    uint depthIndex;      // 深度(R32_Float, reverse-Z)の SRV
    uint ssaoIndex;       // SSAO AO term(R8_Uint, 255=遮蔽なし)の SRV
    uint sceneColorIndex; // HDR シーンカラー(RGBA16F)の SRV
    float exposure;       // SceneColorHdr 表示用の露出
    float nearPlane;      // reverse-Z 線形化用の near(ワールド単位)
    uint pad0;            // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
    uint pad2;
};
ConstantBuffer<DebugViewPassConstants> gDebugViewConstants : register(b2);

struct VsOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsDebugView(uint id : SV_VertexID)
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    VsOut output;
    output.uv = uv;
    output.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

// DeferredLighting.slang と同じ octahedral デコード。
float3 OctDecode(float2 f)
{
    f = f * 2.0 - 1.0;
    float3 n = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-n.z);
    n.x += n.x >= 0.0 ? -t : t;
    n.y += n.y >= 0.0 ? -t : t;
    return normalize(n);
}

float3 LinearToSrgb(float3 c)
{
    const float3 lo = c * 12.92;
    const float3 hi = 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
    return select(c <= 0.0031308, lo, hi);
}

float4 SampleFloatTexture(uint srvIndex, int2 pixel)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srvIndex;
    Texture2D<float4> texture = handle;
    return texture.Load(int3(pixel, 0));
}

[shader("pixel")]
float4 PsDebugView(VsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy); // 全バッファ画面同寸 → 1:1 Load

    float3 color = float3(1.0, 0.0, 1.0); // 未知モードはマゼンタ
    switch (gDebugViewConstants.mode)
    {
    case kDebugViewAlbedo:
        color = LinearToSrgb(SampleFloatTexture(gDebugViewConstants.albedoIndex, pixel).rgb);
        break;
    case kDebugViewNormal:
        color = OctDecode(SampleFloatTexture(gDebugViewConstants.normalIndex, pixel).xy) * 0.5 + 0.5;
        break;
    case kDebugViewRoughness:
        color = SampleFloatTexture(gDebugViewConstants.rmIndex, pixel).xxx;
        break;
    case kDebugViewMetallic:
        color = SampleFloatTexture(gDebugViewConstants.rmIndex, pixel).yyy;
        break;
    case kDebugViewDepth:
    {
        // reverse-Z(無限遠 far)→ view 空間距離 = near / depth。対数スケールでグレースケール化
        // (~1m で暗灰、遠方ほど白。depth=0(遠平面)は黒)。
        const float depth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (depth <= 0.0)
        {
            color = float3(0.0, 0.0, 0.0);
        }
        else
        {
            const float viewDepth = gDebugViewConstants.nearPlane / depth;
            color = saturate(log2(1.0 + viewDepth) / 16.0).xxx;
        }
        break;
    }
    case kDebugViewSsao:
    {
        DescriptorHandle<Texture2D<uint>> ssaoHandle = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.ssaoIndex;
        Texture2D<uint> ssaoTex = ssaoHandle;
        color = (float(ssaoTex.Load(int3(pixel, 0))) / 255.0).xxx;
        break;
    }
    case kDebugViewSceneColorHdr:
        // トーンマップ無しの生 HDR(露出のみ)。1.0 超のクリップ領域がそのまま白で見える。
        color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * gDebugViewConstants.exposure));
        break;
    default:
        break;
    }
    return float4(color, 1.0);
}
