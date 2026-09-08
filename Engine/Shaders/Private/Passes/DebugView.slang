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
// VisBuffer のメッシュレット分割(要 r.VisBuffer 1)。ラスタが実際に書いた画素だけが色づく。
static const uint kDebugViewMeshlet = 13;
// パイプライン帰属: 各画素をどのジオメトリ経路が描いたかで色分け(緑=VisBuffer/メッシュレット 赤=レガシー)。
static const uint kDebugViewPipelineAttribution = 14;
// ---- マイクロポリゴン(MPH)デバッグビュー(GDC2026 Anvil p91「Triangle Ratio View」/ p94 Overdraw 相当) ----
static const uint kDebugViewTriangleDensity = 15; // 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満)
static const uint kDebugViewClusterLod = 16;      // クラスタ LOD 段(cullInfo.lodError×maxScale の log2 バンド)
static const uint kDebugViewRasterClass = 17;     // SW/HW ラスタ帰属(hybrid の slotClass)
static const uint kDebugViewOverdraw = 18;        // 画素あたりのラスタ回数(HW 経路の PS カウンタ)
// Unlit: ライティング無しの見た目確認。ジオメトリ = アルベドそのまま、背景(depth=0)= 空の HDR に露出のみ。
static const uint kDebugViewUnlit = 19;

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
    float exposure;       // SceneColorHdr / AmbientSh 表示用の露出(マニュアル値。自動露出バッファがあればそちらが優先)
    float nearPlane;      // reverse-Z 線形化用の near(ワールド単位)
    uint tlasIndex;       // RT モード: シーン TLAS(無効=RT シーン未構築)
    uint shadeTableIndex; // RT モード: ヒットシェーディングテーブル(raw SRV)
    uint shadeTableOffset;

    float4x4 invViewProj; // RT モード: カメラレイ復元(clip→world)

    float3 cameraPos;     // RT モード: レイ原点
    uint ambientShIndex;  // AmbientSh モード: 現在の拡散アンビエント SH(raw SRV。無効=無し)

    uint hzbIndex;        // Hzb モード: 深度ピラミッド全 mip の SRV(無効=無し)
    uint hzbMip;          // Hzb モード: 表示する mip レベル
    uint visBufferIndex;  // Meshlet モード: VisBuffer(Texture2D<uint>)の SRV(無効=VisBuffer 経路に入っていない)
    uint meshletInstancesIndex; // Meshlet モード: MeshletInstanceGpu 配列(128B)の raw SRV

    uint countersIndex;    // Meshlet モード: [0]=可視インスタンス数 [4]=合計スロット数
    uint drawArgsIndex;    // Meshlet モード: uint4 = D3D12_DRAW_ARGUMENTS
    uint visibleListIndex; // Meshlet モード: uint2 {instanceIndex, meshletIndex}
    uint occludedFlagsIndex; // Meshlet モード debug: per-slot occluded フラグ(赤で塗る。無効=なし)

    float4x4 meshletViewProj; // Meshlet モード: ラスタと同じ view-proj(VS の再現に使う)

    // SceneColorHdr / AmbientSh モード: 自動露出状態バッファ(AutoExposure.slang。Tonemap と同じ読み方)の
    // raw SRV。無効(0xFFFFFFFF)= マニュアル露出(exposure)。通常描画と同じ明るさで可視化するため。
    uint exposureBufferIndex;
    uint pad0;            // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint hzbWidth;        // Hzb モード: Hi-Z mip0 の幅(= 描画解像度を 2 冪へ切り上げた半分)
    uint hzbHeight;       // Hzb モード: Hi-Z mip0 の高さ

    // ---- MPH デバッグビュー(15-18) ----
    uint slotClassIndex;  // RasterClass: hybrid の密 slotClass(raw SRV。無効 = 非 hybrid = 全 HW)
    uint overdrawIndex;   // Overdraw: 画素毎ラスタ回数(raw SRV uint × w×h。無効 = 未計上)
    uint screenWidth;     // TriangleDensity: NDC → px 換算 / Overdraw: 行ストライド
    uint screenHeight;
};
ConstantBuffer<DebugViewPassConstants> gDebugViewConstants : register(b2);

import ZnShaders.Core.Color;
import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.MeshletGpuScene;  // MPH ビュー: payload → 可視リスト → インスタンス/メッシュレット/三角形の復元
import ZnShaders.Core.Normal;           // OctDecode(G-Buffer 法線)
import ZnShaders.Core.View;             // CameraRayDirection(RT モードのカメラレイ)
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Debug.S2h;             // シェーダ内デバッグ印字(左上のモード表示)
import ZnShaders.Shading.DeferredCommon; // EvaluateIrradianceSh(AmbientSh モード)
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(Tonemap と同じ自動露出の解決)

// 表示用露出(自動露出バッファが有効かつ初期化済みならその値、それ以外はマニュアル値。Tonemap と同じ規則)。
float DebugViewExposure()
{
    return ResolveExposure(gDebugViewConstants.exposureBufferIndex, gDebugViewConstants.exposure);
}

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

// Hi-Z の指定 mip を読む。Hi-Z は 2 冪サイズ(HzbPass::HalfDimension)で、SPD が画面全体をその
// 全域へ写している(= Hi-Z の uv は画面 uv と同じ。SSR / メッシュレットカリングもこの写像で読む)。
// 画面が 2 冪でないとき mip0 は画面の厳密な半分ではないので、シフトではなく uv で引くこと。
float SampleHzbMip(uint srvIndex, int2 pixel, uint mip, uint2 hzbSize, uint2 screenSize)
{
    Texture2D<float4> texture = (DescriptorHandle<Texture2D<float4>>)srvIndex;
    const int2 mipSize = int2(max(hzbSize >> mip, uint2(1, 1)));
    const float2 uv = (float2(pixel) + 0.5) / float2(max(screenSize, uint2(1, 1)));
    const int2 texel = clamp(int2(uv * float2(mipSize)), int2(0, 0), mipSize - 1);
    return texture.Load(int3(texel, int(mip))).x;
}

// 整数 ID から色相を散らす(隣接 ID を別色にする = 境界が見える)。RtInstance / Meshlet が共用。
float3 DebugHashColor(uint v)
{
    v ^= v >> 16; v *= 0x7FEB352Du; v ^= v >> 15; v *= 0x846CA68Bu; v ^= v >> 16;
    return float3(float(v & 1023) / 1023.0, float((v >> 10) & 1023) / 1023.0, float((v >> 20) & 1023) / 1023.0);
}

// VisBuffer payload の復号(リゾルブと同じ規約: payload-1 = slot<<7 | triangleIndex)。payload==0 は未被覆。
struct DebugVisPayload
{
    bool covered;
    uint slot;
    uint triangleIndex;
};
DebugVisPayload DebugDecodeVisBuffer(int2 pixel)
{
    DebugVisPayload r;
    r.covered = false;
    r.slot = 0;
    r.triangleIndex = 0;
    if (gDebugViewConstants.visBufferIndex == 0xFFFFFFFF)
    {
        return r;
    }
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.visBufferIndex;
    const uint payload = visBuffer.Load(int3(pixel, 0));
    if (payload == 0)
    {
        return r;
    }
    const uint packed = payload - 1;
    r.covered = true;
    r.slot = packed >> 7;
    r.triangleIndex = packed & 0x7F;
    return r;
}

// 「VisBuffer 経路に入っていない / 未被覆」の共通色(MPH ビューで共用)。
float3 DebugMphBackground(bool visBufferAvailable)
{
    return visBufferAvailable ? float3(0.02, 0.02, 0.03) : float3(0.25, 0.0, 0.25);
}

// 符号付き対数量を 3 色ランプへ: t<0 = 赤(細かすぎ)/ t=0 = 緑(基準)/ t>0 = 青(粗い)。span = 飽和幅(log2)。
float3 DebugLogRamp(float t, float span)
{
    const float u = clamp(t / span, -1.0, 1.0);
    const float3 red = float3(0.90, 0.12, 0.10);
    const float3 green = float3(0.10, 0.80, 0.18);
    const float3 blue = float3(0.15, 0.35, 0.95);
    return u < 0.0 ? lerp(green, red, -u) : lerp(green, blue, u);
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
    case kDebugViewUnlit:
    {
        // G-Buffer に emissive は無い(MeshGBuffer で常に 0)ので Unlit = アルベド。背景は空を残して
        // 「ライティングだけ抜いた」絵にする(SceneColorHdr と同じ露出・クリップ)。
        const float unlitDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (unlitDepth <= 0.0 && gDebugViewConstants.sceneColorIndex != 0xFFFFFFFF)
        {
            color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * DebugViewExposure()));
        }
        else
        {
            color = LinearToSrgb(SampleFloatTexture(gDebugViewConstants.albedoIndex, pixel).rgb);
        }
        break;
    }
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
        // ジオメトリ無し(reverse-Z 深度 0 = 遠平面)は AO=1(白)固定。背景の view 空間深度は
        // 遠平面で退化し、XeGTAO のサンプル歩幅が巨大化 + テンポラルノイズ回転で AO term が
        // 毎フレームちらつく。実ライティングは背景に SSAO を掛けない(depth=0 は baseColor 直返し)
        // ので無害だが、生 term を出すこのデバッグ表示だけがそれを見せてしまう。深度でマスクして消す。
        const float ssaoDepth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        if (ssaoDepth <= 0.0 || gDebugViewConstants.ssaoIndex == 0xFFFFFFFF)
        {
            // SSAO Off(r.SSAO.Quality 0)= AO term 無し=遮蔽なし、も同じく白。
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
        color = LinearToSrgb(saturate(SampleFloatTexture(gDebugViewConstants.sceneColorIndex, pixel).rgb * DebugViewExposure()));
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
            color = LinearToSrgb(saturate(irradiance * DebugViewExposure()));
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
            const float depth = SampleHzbMip(gDebugViewConstants.hzbIndex, pixel, gDebugViewConstants.hzbMip,
                uint2(gDebugViewConstants.hzbWidth, gDebugViewConstants.hzbHeight),
                uint2(gDebugViewConstants.screenWidth, gDebugViewConstants.screenHeight));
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
    case kDebugViewMeshlet:
    {
        // VisBuffer(R32_UINT)を **リゾルブと同じ規約**で復号する: payload-1 → slot<<7 | triangleIndex。
        // slot は可視メッシュレット 1 個と 1:1 なので、visibleList を読まずにメッシュレット分割が出る。
        // 色 = slot のハッシュ、明度 = 三角形 index(メッシュレット内の三角形境界も見える)。
        if (gDebugViewConstants.visBufferIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25); // VisBuffer 経路に入っていない(r.VisBuffer 0 / メッシュレット無し)
            break;
        }
        Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.visBufferIndex;
        const uint payload = visBuffer.Load(int3(pixel, 0));
        if (payload == 0)
        {
            color = float3(0.02, 0.02, 0.03); // クリア値 = **ラスタが 1 画素も書いていない**(黒に見える絵の直接の証拠)
            break;
        }
        const uint packed = payload - 1;
        const uint slot = packed >> 7;
        const uint triangleIndex = packed & 0x7F;
        // **色はメッシュレットの同一性(instance, meshlet)から引く**。slot は「今フレームの可視リスト内の
        // 位置」なのでカメラを動かすと変わる = 色がちらつく。同一性で引けばカメラを動かしても色は不変。
        // +1 しているのは DebugHashColor(0) が真っ黒になり「描かれていない」と区別できなくなるため。
        uint tint = slot + 1;
        if (gDebugViewConstants.visibleListIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.visibleListIndex;
            const uint2 visible = visibleList.Load2(slot * 8); // {instanceIndex, meshletIndex}
            tint = visible.x * 8191u + visible.y + 1u;
        }
        color = DebugHashColor(tint) * (0.65 + 0.35 * (float(triangleIndex) / 127.0));
        // debug(r.VisBuffer.OcclusionDebug): このスロットが「occlusion で消される判定」だったら赤く塗る。
        // 見えているのに赤い = 過剰カリング(誤って消えるメッシュレット)を目で特定できる。
        if (gDebugViewConstants.occludedFlagsIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer occludedFlags = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.occludedFlagsIndex;
            if (occludedFlags.Load(slot * 4) != 0)
            {
                color = lerp(color, float3(1.0, 0.0, 0.0), 0.75);
            }
        }
        break;
    }
    case kDebugViewPipelineAttribution:
    {
        // どのジオメトリ経路が各画素を描いたかで色分け(Anvil の緑/青/赤デバッグビュー相当)。
        // 緑 = VisBuffer/メッシュレット経路 / 赤 = レガシーラスタ(= 高速経路から落ちた物)/ 暗 = 背景。
        // 判定: VisBuffer 被覆(payload != 0)= メッシュレット、深度あり & VisBuffer 未被覆 = レガシー。
        // visBufferIndex が無効(r.VisBuffer 0)なら被覆ゼロ扱い = 深度のある画素は全てレガシー(正しい)。
        const float depth = SampleFloatTexture(gDebugViewConstants.depthIndex, pixel).x;
        uint payload = 0;
        if (gDebugViewConstants.visBufferIndex != 0xFFFFFFFF)
        {
            Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gDebugViewConstants.visBufferIndex;
            payload = visBuffer.Load(int3(pixel, 0));
        }
        if (payload != 0)
        {
            color = float3(0.10, 0.80, 0.18); // メッシュレット / VisBuffer 経路
        }
        else if (depth > 0.0)
        {
            color = float3(0.85, 0.12, 0.10); // レガシーラスタ経路(深度はあるが VisBuffer 未被覆)
        }
        else
        {
            color = float3(0.02, 0.02, 0.03); // 背景
        }
        // 形が読めるよう深度で軽く陰影(帰属の色相は保ち明度だけ変える)。
        if (depth > 0.0)
        {
            const float viewDepth = gDebugViewConstants.nearPlane / depth;
            color *= 0.55 + 0.45 * saturate(log2(1.0 + viewDepth) / 16.0);
        }
        break;
    }
    case kDebugViewTriangleDensity:
    {
        // GDC2026 Anvil p91「Triangle Ratio View」: 画素を描いた三角形のスクリーン面積を、payload → 可視リスト →
        // インスタンス → メッシュレット三角形 → 3 頂点をラスタと同じ行列で投影して求める。
        // 緑 = 1 三角形/px(LOD 閾値 r.VisBuffer.LodPixelError の狙い)/ 青 = 粗い(LOD を上げられる余地)/
        // 赤 = 1px 未満(HW ラスタの 2x2 quad が空回り = SW ラスタ / r.VisBuffer.SwPixelThreshold の対象)。
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF
            && gDebugViewConstants.visibleListIndex != 0xFFFFFFFF
            && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        const uint2 visible = LoadVisibleListEntry(gDebugViewConstants.visibleListIndex, vis.slot);
        const MeshletInstanceRecord instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, visible.x);
        ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)instance.meshletBufferSrv;
        const uint4 header = LoadMeshletHeader(meshletData, visible.y);
        const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, vis.triangleIndex, false);
        ByteAddressBuffer vertices = (DescriptorHandle<ByteAddressBuffer>)instance.vertexBufferSrv;
        const float2 screenSize = float2(gDebugViewConstants.screenWidth, gDebugViewConstants.screenHeight);
        float2 screen[3];
        [unroll] for (uint k = 0; k < 3; ++k)
        {
            const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, tri[k]);
            const float3 positionWorld = TransformPoint(instance,
                LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes));
            const float4 clip = mul(gDebugViewConstants.meshletViewProj, float4(positionWorld, 1.0));
            // near またぎ(w<=0)の頂点は面積が発散するので w を下限クランプ(可視画素は必ず前方にある)。
            const float w = max(clip.w, 1e-4);
            screen[k] = (clip.xy / w) * float2(0.5, -0.5) * screenSize;
        }
        const float2 e1 = screen[1] - screen[0];
        const float2 e2 = screen[2] - screen[0];
        const float areaPx = max(0.5 * abs(e1.x * e2.y - e1.y * e2.x), 1e-6);
        // log2(面積): 0 = 1px(緑)。±4 段で飽和(赤 = 1/16px 以下、青 = 16px 以上)。
        color = DebugLogRamp(log2(areaPx), 4.0);
        break;
    }
    case kDebugViewClusterLod:
    {
        // クラスタ LOD 段。DAG にレベル番号は無いので、cullInfo.lodError(ローカル)× maxScale = ワールド誤差の
        // log2 バンドで着色する(DAG は 1 段ごとに誤差が概ね倍になる = バンド ≒ レベル)。同一メッシュ内の
        // 段差(粗 LOD が混じる境目)と、遠景で粗くなっているかが読める。cullInfo 無し(v2 cook)は灰色。
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF
            && gDebugViewConstants.visibleListIndex != 0xFFFFFFFF
            && gDebugViewConstants.meshletInstancesIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        const uint2 visible = LoadVisibleListEntry(gDebugViewConstants.visibleListIndex, vis.slot);
        const MeshletInstanceRecord instance = LoadMeshletInstance(gDebugViewConstants.meshletInstancesIndex, visible.x);
        if (instance.cullInfoOffsetBytes == 0)
        {
            color = float3(0.45, 0.45, 0.45); // DAG 無し(離散 LOD の v2 cook)
            break;
        }
        ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)instance.meshletBufferSrv;
        // MeshletCullInfo(48B): lodCenter(12) lodRadius(4) **lodError(4 @16)** parentCenter/Radius/Error。
        const float lodErrorLocal = asfloat(meshletData.Load(instance.cullInfoOffsetBytes + visible.y * kMeshletCullInfoStrideBytes + 16));
        const float errorWorld = lodErrorLocal * instance.maxScale;
        if (errorWorld <= 0.0)
        {
            color = float3(0.95, 0.95, 0.95); // 誤差 0 = LOD0(最詳細・簡約前)
            break;
        }
        // バンド = floor(log2(誤差[mm]))。色相を 1 段ずつ回す(隣接段が別色 = 境目が見える)。
        const int band = int(floor(log2(max(errorWorld * 1000.0, 1.0))));
        color = DebugHashColor(uint(band) * 2654435761u + 7u) * 0.85 + 0.15;
        break;
    }
    case kDebugViewRasterClass:
    {
        // SW/HW ラスタ帰属(hybrid r.VisBuffer.SwRaster 2 のとき、カリングが 1 回だけ書いた密 slotClass)。
        // シアン = HW(メッシュシェーダ)/ オレンジ = SW(コンピュート)。非 hybrid は slotClass 無し = 全 HW 色。
        const bool available = gDebugViewConstants.visBufferIndex != 0xFFFFFFFF;
        const DebugVisPayload vis = DebugDecodeVisBuffer(pixel);
        if (!available || !vis.covered)
        {
            color = DebugMphBackground(available);
            break;
        }
        const bool sw = gDebugViewConstants.slotClassIndex != 0xFFFFFFFF
            && MeshletSlotIsSw(gDebugViewConstants.slotClassIndex, vis.slot);
        color = sw ? float3(0.95, 0.55, 0.10) : float3(0.10, 0.70, 0.85);
        color *= 0.7 + 0.3 * (float(vis.triangleIndex) / 127.0); // 三角形境界を薄く見せる
        break;
    }
    case kDebugViewOverdraw:
    {
        // 画素あたりのラスタ回数(HW 経路の PS が InterlockedAdd したカウンタ。深度テスト前の全フラグメント =
        // クラスタ内/クラスタ間の重なりがそのまま出る。GDC2026 Anvil p94 の「Overdraw/Clusters」相当)。
        // 1 = 暗緑 → 2 黄 → 4 橙 → 8+ 赤。0 = 背景。SW ラスタ / cook 済み masked PS は計上しない(既知制限)。
        if (gDebugViewConstants.overdrawIndex == 0xFFFFFFFF)
        {
            color = float3(0.25, 0.0, 0.25);
            break;
        }
        ByteAddressBuffer overdraw = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.overdrawIndex;
        const uint count = overdraw.Load((uint(pixel.y) * gDebugViewConstants.screenWidth + uint(pixel.x)) * 4);
        if (count == 0)
        {
            color = float3(0.02, 0.02, 0.03);
            break;
        }
        const float t = saturate(log2(float(count)) / 3.0); // 1→0, 8→1
        const float3 low = float3(0.05, 0.45, 0.10);
        const float3 mid = float3(0.95, 0.85, 0.15);
        const float3 high = float3(0.95, 0.15, 0.10);
        color = t < 0.5 ? lerp(low, mid, t * 2.0) : lerp(mid, high, (t - 0.5) * 2.0);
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

        // Meshlet モードは **GPU が実際に読んだ値**を続けて印字する。「画面は真っ黒なのに args は非ゼロ」
        // のような食い違いを、CPU 側の readback(数フレーム遅延・別経路)を介さずその場で確定させる。
        //   VIS <可視インスタンス数> <合計スロット数>       ← カリングの counters
        //   ARG <DispatchMesh のグループ数> <y>            ← ラスタが読む間接引数(= 合計スロット数)
        //   LST <slot0 の instanceIndex> <meshletIndex>     ← 可視リスト(meshletIndex = -1 は空きスロット)
        //   MAT <model 列0.x> <平行移動 xyz>                ← インスタンス変換(全 0 なら頂点が原点へ潰れる)
        if (gDebugViewConstants.mode == kDebugViewMeshlet && gDebugViewConstants.countersIndex != 0xFFFFFFFF)
        {
            ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.countersIndex;
            ByteAddressBuffer drawArgs = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.drawArgsIndex;
            ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.visibleListIndex;
            ByteAddressBuffer instances = (DescriptorHandle<ByteAddressBuffer>)gDebugViewConstants.meshletInstancesIndex;
            const uint2 counts = counters.Load2(0);
            const uint4 args0 = drawArgs.Load4(0);
            const uint2 list0 = visibleList.Load2(0); // {instanceIndex, meshletIndex}
            const uint instanceIndex = list0.x;
            const float4 column0 = asfloat(instances.Load4(instanceIndex * 128 + 0));
            const float4 column3 = asfloat(instances.Load4(instanceIndex * 128 + 48));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _V, _I, _S, _SPACE);
            s2h_printInt(s2h, int(counts.x));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(counts.y));

            // 単一コマンドの D3D12_DISPATCH_MESH_ARGUMENTS: {合計スロット数, 1, 1}(グループ数 = メッシュレット数)。
            s2h_printLF(s2h);
            s2h_printTxt(s2h, _A, _R, _G, _SPACE);
            s2h_printInt(s2h, int(args0.x));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(args0.y));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _L, _S, _T, _SPACE);
            s2h_printInt(s2h, int(list0.x));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(list0.y));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _M, _A, _T, _SPACE);
            s2h_printFloat(s2h, column0.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, column3.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, column3.y);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, column3.z);

            // ---- VS(VisBufferRaster.slang)の頂点フェッチを slot0/三角形0/頂点0 について再現する ----
            // カリングが一切触らない領域(頂点バッファ SRV・meshletVertices/triangles オフセット)を
            // ここで初めて読む。ラスタだけが空になる症状は、この区間で座標が壊れていれば説明がつく。
            const float4 column1 = asfloat(instances.Load4(instanceIndex * 128 + 16));
            const float4 column2 = asfloat(instances.Load4(instanceIndex * 128 + 32));
            const uint4 misc0 = instances.Load4(instanceIndex * 128 + 96);  // {vertexSrv, meshletSrv, lodCount, flags}
            const uint4 misc1 = instances.Load4(instanceIndex * 128 + 112); // {lodsOff, verticesOff, trianglesOff, slotTableOff}

            ByteAddressBuffer meshletData = (DescriptorHandle<ByteAddressBuffer>)misc0.y;
            const uint4 header = meshletData.Load4(list0.y * 32 + 16); // {cone, vertexOffset, triangleOffset, counts}
            const uint packedTriangle = meshletData.Load(misc1.z + header.z * 4);
            const uint localVertex = packedTriangle & 0xFF;
            const uint globalVertex = meshletData.Load(misc1.y + (header.y + localVertex) * 4);

            ByteAddressBuffer meshVertices = (DescriptorHandle<ByteAddressBuffer>)misc0.x;
            const float3 positionLocal = LoadMeshVertexPosition(meshVertices, globalVertex * kMeshVertexStrideBytes);
            const float3 positionWorld = column0.xyz * positionLocal.x + column1.xyz * positionLocal.y
                + column2.xyz * positionLocal.z + column3.xyz;
            const float4 clip = mul(gDebugViewConstants.meshletViewProj, float4(positionWorld, 1.0));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _S, _R, _V, _SPACE);
            s2h_printInt(s2h, int(misc0.x)); // 頂点バッファの bindless index(カリングは使わない)
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(misc0.y));
            s2h_printSpace(s2h, 1.0);
            s2h_printInt(s2h, int(globalVertex));

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _P, _O, _S, _SPACE);
            s2h_printFloat(s2h, positionWorld.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, positionWorld.y);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, positionWorld.z);

            // 末尾寄りのスロット(100)の可視リスト。0 なら空きスロット(メッシュレット単位でカリング済み)。
            {
                const uint2 list100 = visibleList.Load2(100 * 8);
                s2h_printLF(s2h);
                s2h_printTxt(s2h, _L, _1, _0, _0, _SPACE);
                s2h_printInt(s2h, int(list100.x)); // instanceIndex + 1(0 = 空き)
                s2h_printSpace(s2h, 1.0);
                s2h_printInt(s2h, int(list100.y)); // meshletIndex
            }

            s2h_printLF(s2h);
            s2h_printTxt(s2h, _C, _L, _P, _SPACE);
            s2h_printFloat(s2h, clip.x);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, clip.y);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, clip.z);
            s2h_printSpace(s2h, 1.0);
            s2h_printFloat(s2h, clip.w);
        }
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

SamplerState gDebugLinearWrap : register(s3);

[shader("pixel")]
float4 PsDebugViewRt(FullscreenVsOut input) : SV_Target0
{
    if (gDebugViewConstants.tlasIndex == 0xFFFFFFFF)
    {
        return float4(0.25, 0.0, 0.0, 1.0); // RT シーン未構築(非対応/メッシュ 0)
    }

    // カメラレイ(無限遠 reverse-Z の depth=0 逆射影 = 純方向。パス定数の invViewProj を使う)。
    const float3 dir = CameraRayDirection(gDebugViewConstants.invViewProj, input.uv);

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
    const MeshVertex v0 = LoadMeshVertex(vertices, a.y + i0 * kMeshVertexStrideBytes);
    const MeshVertex v1 = LoadMeshVertex(vertices, a.y + i1 * kMeshVertexStrideBytes);
    const MeshVertex v2 = LoadMeshVertex(vertices, a.y + i2 * kMeshVertexStrideBytes);
    const float3 p0 = v0.position;
    const float3 p1 = v1.position;
    const float3 p2 = v2.position;

    // 法線は反変 = WorldToObject(逆行列)の row-vector 積(= 逆転置)。ObjectToWorld 直変換だと
    // 非一様スケールで歪む。DXR が両行列を提供しているのはこのため。
    const float3x3 worldToObject = (float3x3)query.CommittedWorldToObject3x4();
    float3 n = mul(cross(p1 - p0, p2 - p0), worldToObject);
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
    const float2 uv0 = v0.uv;
    const float2 uv1 = v1.uv;
    const float2 uv2 = v2.uv;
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
