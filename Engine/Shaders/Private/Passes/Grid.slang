// エディタ床グリッドのフルスクリーンパス。Y=0 平面へ無限グリッドを解析描画し、tonemap 後の LDR
// シーンカラー(sRGB エンコード済み B8G8R8A8)へプリマルチプライドアルファで合成する。
// tonemap 後に描くのは意図的: HDR 段だと exposure×トーンマップで線が飽和して真っ白になるため
// (色を素直な表示値で指定でき、明るさが exposure に依存しない)。
// ワールド復元は PerView(b1)の invViewProj / cameraWorldPos を使う。深度は G-Buffer の reverse-Z
// 深度を SRV で読み、グリッド交点がジオメトリより奥なら破棄する。
// フェードは地平線(グレージング角)主体 + 遠方のモアレ抑制の緩い距離フェード。

import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;

// パス定数(b2)。C++ は生成ミラー(.g.h の gGridConstantsCB)を充填し SetPassConstants で供給する。
struct GridPassConstants
{
    uint depthTextureIndex; // シーン深度(D32_Float, reverse-Z)の SRV
    float minorSpacing;     // 細線の間隔(ワールド単位。既定 1m)
    float majorSpacing;     // 太線の間隔(ワールド単位。既定 10m)
    float minorLineWidth;   // 細線の線幅(テクセル)
    float majorLineWidth;   // 太線・軸線の線幅(テクセル)
    float horizonFade;      // 地平線フェードの閾値(abs(rayDir.y) の smoothstep 0..this)。小さいほど地平線際まで描く
    float pad0;             // 16B 境界合わせ(生成ミラーの sizeof 一致条件)
    float pad1;
    float4 minorColor;      // 細線色(rgb)+ 強度(a)
    float4 majorColor;      // 太線色(rgb)+ 強度(a)
    float4 axisColorX;      // X 軸線(z=0 上)の色 + 強度
    float4 axisColorZ;      // Z 軸線(x=0 上)の色 + 強度
};
ConstantBuffer<GridPassConstants> gGridConstants : register(b2);

[shader("vertex")]
FullscreenVsOut VsGrid(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// XZ 格子ライン強度(0..1)。座標をピクセル単位の微分で正規化し、線の中心で 1・間で 0(アナリティック AA)。
// widthPx で線幅(テクセル)を制御する。x/z 両軸のうち近い方を採用。
float GridLine(float2 coordXZ, float spacing, float widthPx)
{
    const float2 c = coordXZ / spacing;
    const float2 deriv = max(fwidth(c) * widthPx, 1e-8);
    const float2 distToLine = abs(frac(c - 0.5) - 0.5) / deriv;
    return 1.0 - saturate(min(distToLine.x, distToLine.y));
}

// 単一の主軸ライン(coord≈0 の直線)の強度。線幅は widthPx テクセル。
float AxisLine(float coord, float widthPx)
{
    const float deriv = max(fwidth(coord) * widthPx, 1e-8);
    return 1.0 - saturate(abs(coord) / deriv);
}

[shader("pixel")]
float4 PsGrid(FullscreenVsOut input) : SV_Target0
{
    const int2 pixel = int2(input.position.xy);

    // ---- カメラからのワールドレイを復元(原点 = cameraWorldPos、方向 = 近平面点への逆投影)。 ----
    // reverse-Z(無限遠 far)では depth 0 = 無限遠 → w≈0 で NaN になる。近平面(depth 1)は w 有限なので
    // 近平面上の点を逆投影し、そこへの方向をレイ方向にする(NaN 回避)。
    const float2 ndc = input.uv * float2(2, -2) + float2(-1, 1);
    const float4 nearH = mul(gViewParams.invViewProj, float4(ndc, 1.0, 1.0)); // reverse-Z: depth 1 = 近平面
    const float3 nearWorld = nearH.xyz / nearH.w;
    const float3 camPos = gViewParams.cameraWorldPos;
    const float3 rayDir = normalize(nearWorld - camPos);

    // ---- Y=0 平面との交差。平面が背後/ほぼ平行なら描かない。 ----
    if (abs(rayDir.y) < 1e-6)
    {
        discard;
    }
    const float t = -camPos.y / rayDir.y;
    if (t <= 0.0)
    {
        discard;
    }
    const float3 hit = camPos + rayDir * t;

    // ---- 深度テスト(reverse-Z: 大きいほど手前)。交点をクリップへ投影し、ジオメトリより奥なら破棄。 ----
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gGridConstants.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    const float sceneDepth = depthTex.Load(int3(pixel, 0)).x;
    const float4 hitClip = mul(gViewParams.viewProj, float4(hit, 1.0));
    if (hitClip.w <= 0.0)
    {
        discard; // カメラ背後
    }
    const float hitDepth = hitClip.z / hitClip.w;
    if (hitDepth < sceneDepth)
    {
        discard; // ジオメトリの方が手前 = グリッドは隠れる
    }

    // ---- 格子ライン(細/太)+ 主軸。強い順に上書きする(minor → major → 軸)。 ----
    const float2 groundXZ = float2(hit.x, hit.z);
    const float minorLine = GridLine(groundXZ, gGridConstants.minorSpacing, gGridConstants.minorLineWidth);
    const float majorLine = GridLine(groundXZ, gGridConstants.majorSpacing, gGridConstants.majorLineWidth);
    const float axisX = AxisLine(hit.z, gGridConstants.majorLineWidth); // z=0 に沿う線 → ワールド X 軸
    const float axisZ = AxisLine(hit.x, gGridConstants.majorLineWidth); // x=0 に沿う線 → ワールド Z 軸

    float3 color = gGridConstants.minorColor.rgb;
    float alpha = minorLine * gGridConstants.minorColor.a;
    if (majorLine * gGridConstants.majorColor.a > alpha)
    {
        color = gGridConstants.majorColor.rgb;
        alpha = majorLine * gGridConstants.majorColor.a;
    }
    if (axisX * gGridConstants.axisColorX.a > alpha)
    {
        color = gGridConstants.axisColorX.rgb;
        alpha = axisX * gGridConstants.axisColorX.a;
    }
    if (axisZ * gGridConstants.axisColorZ.a > alpha)
    {
        color = gGridConstants.axisColorZ.rgb;
        alpha = axisZ * gGridConstants.axisColorZ.a;
    }

    // ---- フェード: 地平線(グレージング角)のみ。 ----
    // カメラ距離ベースのフェードは真下が明るい「スポットライト」状の同心ムラになるため使わない。
    // 遠方の線の減衰は GridLine/AxisLine 内の fwidth AA(スクリーン密度に応じて自然に薄くなる)が担う。
    // ここでは視線と地面のなす角(rayDir.y の絶対値)で地平線際だけをフェードする(画面上下方向の
    // 単調フェード=放射状にならない)。
    const float grazing = abs(rayDir.y); // 0 = 水平(地平線)、1 = 真下
    alpha *= smoothstep(0.0, gGridConstants.horizonFade, grazing);

    if (alpha <= 0.0)
    {
        discard;
    }

    // プリマルチプライドアルファ(SrcBlend=One, DestBlend=InvSrcAlpha に対応)。
    return float4(color * alpha, alpha);
}
