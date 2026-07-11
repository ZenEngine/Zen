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
// レイトレースの検証ビュー(専用エントリ PsDebugViewRt。TLAS/シェーディングテーブルの正しさが直接見える)。
static const uint kDebugViewRtAlbedo = 8;
static const uint kDebugViewRtNormal = 9;
static const uint kDebugViewRtInstance = 10;
// 拡散アンビエント SH の可視化(ベイク前=空/ベイク後=プローブ の差分確認用)。
static const uint kDebugViewAmbientSh = 11;
// Hi-Z(深度ピラミッド)の可視化。hzbMip で表示するレベルを選ぶ(GPU オクルージョンの土台の確認用)。
static const uint kDebugViewHzb = 12;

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
    float exposure;       // SceneColorHdr / AmbientSh 表示用の露出
    float nearPlane;      // reverse-Z 線形化用の near(ワールド単位)
    uint tlasIndex;       // RT モード: シーン TLAS(無効=RT シーン未構築)
    uint shadeTableIndex; // RT モード: ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;

    float4x4 invViewProj; // RT モード: カメラレイ復元(clip→world)

    float3 cameraPos;     // RT モード: レイ原点
    uint ambientShIndex;  // AmbientSh モード: 現在の拡散アンビエント SH(raw SRV。無効=無し)

    uint hzbIndex;        // Hzb モード: 深度ピラミッド全 mip の SRV(無効=無し)
    uint hzbMip;          // Hzb モード: 表示する mip レベル
    uint2 debugPad;       // 16B 境界合わせ
};
ConstantBuffer<DebugViewPassConstants> gDebugViewConstants : register(b2);

import ZnShaders.Core.Color;
import ZnShaders.Core.Normal;           // OctDecode(G-Buffer 法線)
import ZnShaders.Core.View;             // CameraRayDirection(RT モードのカメラレイ)
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Debug.S2h;             // シェーダ内デバッグ印字(左上のモード表示)
import ZnShaders.Shading.DeferredCommon; // EvaluateIrradianceSh(AmbientSh モード)

[shader("vertex")]
FullscreenVsOut VsDebugView(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

float4 SampleFloatTexture(uint srvIndex, int2 pixel)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)srvIndex;
    Texture2D<float4> texture = handle;
    return texture.Load(int3(pixel, 0));
}

// Hi-Z の指定 mip を読む。Hi-Z mip0 は画面の半解像度なので、フル解像度ピクセルは (mip+1) だけシフトする。
float SampleHzbMip(uint srvIndex, int2 pixel, uint mip)
{
    Texture2D<float4> texture = (DescriptorHandle<Texture2D<float4>>)srvIndex;
    const int2 texel = pixel >> (mip + 1);
    return texture.Load(int3(texel, int(mip))).x;
}

[shader("pixel")]
float4 PsDebugView(FullscreenVsOut input) : SV_Target0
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
        // SSAO Off(r.SSAO.Quality 0)のときは AO term が無い=遮蔽なし(白)を表示する。
        if (gDebugViewConstants.ssaoIndex == 0xFFFFFFFF)
        {
            color = float3(1.0, 1.0, 1.0);
        }
        else
        {
            DescriptorHandle<Texture2D<uint>> ssaoHandle = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.ssaoIndex;
            Texture2D<uint> ssaoTex = ssaoHandle;
            color = (float(ssaoTex.Load(int3(pixel, 0))) / 255.0).xxx;
        }
        break;
    }
    case kDebugViewSceneColorHdr:
        // トーンマップ無しの生 HDR(露出のみ)。1.0 超のクリップ領域がそのまま白で見える。
        color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * gDebugViewConstants.exposure));
        break;
    case kDebugViewAmbientSh:
    {
        // G-Buffer 法線で現在の拡散アンビエント SH を評価する(gi.bakeprobe 前後の比較用)。
        // ジオメトリ無し(depth=0)は黒、SH 無しは暗い赤。
        const float depth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (depth <= 0.0)
        {
            color = float3(0.0, 0.0, 0.0);
        }
        else if (gDebugViewConstants.ambientShIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.0);
        }
        else
        {
            const float3 n = OctDecode(SampleFloatTexture(gDebugViewConstants.normalIndex, pixel).xy);
            const float3 irradiance = EvaluateIrradianceSh(gDebugViewConstants.ambientShIndex, n);
            color = LinearToSrgb(saturate(irradiance * gDebugViewConstants.exposure));
        }
        break;
    }
    case kDebugViewHzb:
    {
        // 深度ピラミッド(reverse-Z なので各 texel = タイル内の最遠深度)。深度モードと同じ対数グレースケール。
        if (gDebugViewConstants.hzbIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25);
        }
        else
        {
            const float depth = SampleHzbMip(gDebugViewConstants.hzbIndex, pixel, gDebugViewConstants.hzbMip);
            if (depth <= 0.0)
            {
                color = float3(0.0, 0.0, 0.0);
            }
            else
            {
                const float viewDepth = gDebugViewConstants.nearPlane / depth;
                color = saturate(log2(1.0 + viewDepth) / 16.0).xxx;
            }
        }
        break;
    }
    default:
        break;
    }

    // S2H オーバーレイ: 左上に現在のモード番号(どのビューを見ているかの明示)。
    {
        ContextGather s2h;
        s2h_init(s2h, input.position.xy);
        s2h_setScale(s2h, 2.0);
        s2h_setCursor(s2h, float2(8, 8));
        s2h.textColor = float4(1.0, 0.85, 0.2, 1.0);
        s2h_printTxt(s2h, _D, _B, _G, _SPACE);
        s2h_printInt(s2h, int(gDebugViewConstants.mode));
        color = color * (1.0 - s2h.dstColor.a) + s2h.dstColor.rgb; // premultiplied 合成
    }
    return float4(color, 1.0);
}

// ===== レイトレース検証ビュー(専用エントリ) =====
// RayQuery を含むシェーダは DXR 非対応ハードで PSO 生成に失敗するため、基本の PsDebugView から
// 分離する(C++ DebugViewPass は SupportsRayTracing のときだけこの PSO を作る)。

// 16/32bit インデックス読み(ProbeBake.slang と同じ。テーブルレイアウトは RayTracingScene::ShadeEntry)。
uint DebugLoadIndex(ByteAddressBuffer indices, uint offsetBytes, uint indexIs16bit, uint i)
{
    if (indexIs16bit != 0)
    {
        const uint byteAddress = offsetBytes + i * 2;
        const uint word = indices.Load(byteAddress & ~3u);
        return ((byteAddress & 2u) != 0) ? (word >> 16) : (word & 0xFFFF);
    }
    return indices.Load(offsetBytes + i * 4);
}

// エントリ index から色相を散らす(インスタンス/ジオメトリ境界の確認用)。
float3 DebugHashColor(uint v)
{
    v ^= v >> 16; v *= 0x7FEB352Du; v ^= v >> 15; v *= 0x846CA68Bu; v ^= v >> 16;
    return float3(float(v & 1023) / 1023.0, float((v >> 10) & 1023) / 1023.0, float((v >> 20) & 1023) / 1023.0);
}

SamplerState gDebugLinearWrap : register(s3);

[shader("pixel")]
float4 PsDebugViewRt(FullscreenVsOut input) : SV_Target0
{
    if (gDebugViewConstants.tlasIndex == 0xFFFFFFFF)
    {
        return float4(0.25, 0.0, 0.0, 1.0); // RT シーン未構築(非対応/メッシュ 0)
    }

    // カメラレイ(reverse-Z の近平面逆射影で NaN 回避。パス定数の invViewProj/cameraPos を使う)。
    const float3 dir = CameraRayDirection(gDebugViewConstants.invViewProj, gDebugViewConstants.cameraPos, input.uv);

    DescriptorHandle<RaytracingAccelerationStructure> tlasHandle =
        (DescriptorHandle<RaytracingAccelerationStructure>)gDebugViewConstants.tlasIndex;
    RaytracingAccelerationStructure tlas = tlasHandle;

    RayDesc ray;
    ray.Origin = gDebugViewConstants.cameraPos;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = 10000.0;
    RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed();

    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        return float4(0.03, 0.05, 0.10, 1.0); // ミス = 空色
    }

    const uint entryIndex = query.CommittedInstanceID() + query.CommittedGeometryIndex();
    if (gDebugViewConstants.mode == kDebugViewRtInstance)
    {
        return float4(DebugHashColor(entryIndex), 1.0);
    }

    // シェーディングテーブルから三角形をフェッチ(RayTracingScene::ShadeEntry 32B)。
    DescriptorHandle<ByteAddressBuffer> tableHandle = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.shadeTableIndex;
    ByteAddressBuffer table = tableHandle;
    const uint entryOffset = gDebugViewConstants.shadeTableOffset + entryIndex * 32;
    const uint4 a = table.Load4(entryOffset);
    const uint2 b = table.Load2(entryOffset + 16);

    DescriptorHandle<ByteAddressBuffer> vbHandle = (DescriptorHandle<ByteAddressBuffer>)a.x;
    ByteAddressBuffer vertices = vbHandle;
    DescriptorHandle<ByteAddressBuffer> ibHandle = (DescriptorHandle<ByteAddressBuffer>)a.z;
    ByteAddressBuffer indices = ibHandle;
    const uint primitiveIndex = query.CommittedPrimitiveIndex();
    const uint i0 = DebugLoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 0);
    const uint i1 = DebugLoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 1);
    const uint i2 = DebugLoadIndex(indices, a.w, b.x, primitiveIndex * 3 + 2);
    const float3 p0 = asfloat(vertices.Load3(a.y + i0 * 32));
    const float3 p1 = asfloat(vertices.Load3(a.y + i1 * 32));
    const float3 p2 = asfloat(vertices.Load3(a.y + i2 * 32));

    const float3x3 objectToWorld = (float3x3)query.CommittedObjectToWorld3x4();
    float3 n = mul(objectToWorld, cross(p1 - p0, p2 - p0));
    n = normalize(n + float3(1e-12, 0.0, 0.0));
    if (dot(n, dir) > 0.0)
    {
        n = -n;
    }

    if (gDebugViewConstants.mode == kDebugViewRtNormal)
    {
        return float4(n * 0.5 + 0.5, 1.0);
    }

    // kDebugViewRtAlbedo: アルベド近似 × 固定方向の簡易陰影(形状確認用)。
    const float2 bary = query.CommittedTriangleBarycentrics();
    const float2 uv0 = asfloat(vertices.Load2(a.y + i0 * 32 + 24));
    const float2 uv1 = asfloat(vertices.Load2(a.y + i1 * 32 + 24));
    const float2 uv2 = asfloat(vertices.Load2(a.y + i2 * 32 + 24));
    const float2 uv = uv0 * (1.0 - bary.x - bary.y) + uv1 * bary.x + uv2 * bary.y;
    float3 albedo = float3(0.5, 0.5, 0.5);
    if (b.y != 0xFFFFFFFF)
    {
        DescriptorHandle<Texture2D<float4>> albedoHandle = (DescriptorHandle<Texture2D<float4>>)b.y;
        Texture2D<float4> albedoTex = albedoHandle;
        albedo = albedoTex.SampleLevel(gDebugLinearWrap, uv, 2.0).rgb;
    }
    const float shade = 0.25 + 0.75 * saturate(dot(n, normalize(float3(0.4, 0.8, 0.3))));
    return float4(LinearToSrgb(saturate(albedo * shade)), 1.0);
}
