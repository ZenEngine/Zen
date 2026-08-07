// エディタ開発アイコン(カメラ正対ビルボード)。メッシュを持たないコンポーネント
// (ライト/プローブ/デカール/カメラ等)の位置に、画面上ほぼ一定ピクセルサイズのスプライトを描く。
// 3 用途で同じ VS(ビルボード展開)を共有する:
//  - PsEditorIcon    : LDR カラー合成(深度は PS で手動テスト = DebugPrimitives と同じ規約)
//  - PsEditorIconId  : GPU ピッキングの ID 出力(R32_Uint。深度はシーン深度 DSV に GreaterEqual)
//  - PsEditorIconMask: 選択アウトラインのマスク出力(R8_Unorm。深度なし = 遮蔽越しの全シルエット)
// アトラスは CPU 手続き生成の R8 カバレッジ(EditorIconFeature が所有)。色は push 定数の tint。
import ZnShaders.Scene.PerView;

// push 定数(b0)。C++ 側ミラーは EditorIconFeature.cpp(サイズ static_assert)。
cbuffer IconPushConstants : register(b0)
{
    float3 gIconWorldPos;  // アイコン中心(ワールド)
    float gIconSizePx;     // 画面上のサイズ(ピクセル。クリップ空間展開で距離に依らず一定)
    float2 gUvMin;         // アトラス内セルの UV 矩形
    float2 gUvMax;
    float4 gTint;          // 系統色(a = 全体の不透明度)
    uint gAtlasSrv;        // アトラス(R8 カバレッジ)の bindless SRV
    uint gIconPickingId;   // GPU ピッキング ID(0 = ピック対象外。binder が採番)
    float2 gViewportSize;  // ビューポート寸法(px。収集側が view から詰める)
};

// パス定数(b2)。カラー合成パスだけが使う(手動深度テスト用のシーン深度 SRV)。
struct EditorIconPassConstants
{
    uint depthTextureIndex; // シーン深度(R32_Float, reverse-Z)の SRV
    uint _pad0;
    uint _pad1;
    uint _pad2;
};
ConstantBuffer<EditorIconPassConstants> gEditorIconPass : register(b2);

// GlobalRootSignature の静的サンプラ s2 = LinearClamp(縮小時のエッジを滑らかに)。
SamplerState gIconLinearClampSampler : register(s2);

struct IconVsOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

// 6 頂点 2 三角形のクワッド(コーナーは NDC 向き = y 上)。カリング無し前提。
static const float2 kIconCorners[6] = {
    float2(-1.0, -1.0), float2(1.0, -1.0), float2(-1.0, 1.0),
    float2(1.0, -1.0), float2(1.0, 1.0), float2(-1.0, 1.0),
};

[shader("vertex")]
IconVsOut VsEditorIcon(uint vertexId : SV_VertexID)
{
    const float2 corner = kIconCorners[vertexId];

    IconVsOut output;
    float4 clip = mul(gViewParams.viewProj, float4(gIconWorldPos, 1.0));
    if (clip.w < 0.001)
    {
        // カメラ背後: w<0 の退化位置に落としてクリップさせる(分岐は頂点単位のみ)。
        output.position = float4(0.0, 0.0, 0.0, -1.0);
        output.uv = float2(0.0, 0.0);
        return output;
    }
    // クリップ空間でコーナーを展開する = 距離に依らず画面上一定ピクセルサイズ。
    // NDC 全幅 2 が viewport ピクセルに対応するので、offset_ndc = corner · sizePx / viewportSize。
    clip.xy += corner * (gIconSizePx / gViewportSize) * clip.w;
    output.position = clip;
    // corner(y 上) → uv(y 下)。
    output.uv = lerp(gUvMin, gUvMax, corner * float2(0.5, -0.5) + 0.5);
    return output;
}

float SampleIconCoverage(float2 uv)
{
    DescriptorHandle<Texture2D<float>> atlasHandle = (DescriptorHandle<Texture2D<float>>)gAtlasSrv;
    Texture2D<float> atlas = atlasHandle;
    return atlas.Sample(gIconLinearClampSampler, uv);
}

// ---- LDR カラー合成(プリマルチプライドアルファ。深度は PS で手動 reverse-Z テスト)。 ----
[shader("pixel")]
float4 PsEditorIcon(IconVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float4>> depthHandle =
        (DescriptorHandle<Texture2D<float4>>)gEditorIconPass.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    const float sceneDepth = depthTex.Load(int3(int2(input.position.xy), 0)).x;
    // reverse-Z: 大きいほど手前。アイコンの深度がシーンより奥なら隠す。
    if (input.position.z < sceneDepth)
    {
        discard;
    }

    const float coverage = SampleIconCoverage(input.uv);
    const float alpha = coverage * gTint.a;
    if (alpha < 0.02)
    {
        discard;
    }
    return float4(gTint.rgb * alpha, alpha);
}

// ---- GPU ピッキング ID(深度は PSO 側 = シーン深度 DSV に GreaterEqual・書き込みなし)。 ----
[shader("pixel")]
uint PsEditorIconId(IconVsOut input) : SV_Target0
{
    if (SampleIconCoverage(input.uv) < 0.5)
    {
        discard; // カバレッジのアルファテスト = クリック判定は見た目のシルエットに一致
    }
    return gIconPickingId;
}

// ---- 選択アウトラインのマスク(深度なし = 遮蔽越しでも全シルエット。SelectionOutline と同じ規約)。 ----
[shader("pixel")]
float PsEditorIconMask(IconVsOut input) : SV_Target0
{
    if (SampleIconCoverage(input.uv) < 0.5)
    {
        discard;
    }
    return 1.0;
}
