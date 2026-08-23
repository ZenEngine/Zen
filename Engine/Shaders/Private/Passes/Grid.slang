// エディタ床グリッドのフルスクリーンパス。Y=0 平面へ無限グリッドを解析描画し、tonemap 後の LDR
// シーンカラー(sRGB エンコード済み B8G8R8A8)へプリマルチプライドアルファで合成する。
// tonemap 後に描くのは意図的: HDR 段だと exposure×トーンマップで線が飽和して真っ白になるため
// (色を素直な表示値で指定でき、明るさが exposure に依存しない)。
// ワールド復元は PerView(b1)の invViewProj / cameraWorldPos を使う。深度は G-Buffer の reverse-Z
// 深度を SRV で読み、グリッド交点がジオメトリより奥なら破棄する。
// フェードは地平線(グレージング角)のみで、交点計算より前に判定する(グレージング角の巨大な
// 交点座標で fp32 が破綻するのを防ぐ)。格子位相はカメラ相対座標で計算する(絶対座標の frac 禁止)。

import ZnShaders.Scene.PerView;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Core.View; // カメラワールドレイ復元

// パス定数(b2)。C++ は生成ミラー(.g.h の gGridConstantsCB)を充填し SetPassConstants で供給する。
struct GridPassConstants
{
    uint depthTextureIndex; // シーン深度(D32_Float, reverse-Z)の SRV
    float minorSpacing;     // 細線の間隔(ワールド単位。既定 1m)
    float majorSpacing;     // 太線の間隔(ワールド単位。既定 10m)
    float minorLineWidth;   // 細線の線幅(テクセル)
    float majorLineWidth;   // 太線・軸線の線幅(テクセル)
    float horizonFade;      // 地平線フェードの閾値(abs(rayDir.y) の smoothstep 0..this)。小さいほど地平線際まで描く
    float orthographic;     // 1 = 正射影ビュー(レイ=平行・原点=画素ごと。w=0 の方向復元は使えない)
    float pad1;             // 16B 境界合わせ(生成ミラーの sizeof 一致条件)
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

// XZ 格子ライン強度(0..1)。格子位相は「カメラ相対座標 + カメラ位置の spacing 剰余」で作る。
// 絶対ワールド座標を直接 frac へ入れると、カメラが原点から遠いとき fp32 の整数部が仮数を
// 使い切って位相が壊れる(≈840万m で完全消失)ため、カメラ近傍の小さい値だけで計算する。
// 座標はピクセル単位の微分で正規化し、線の中心で 1・間で 0(アナリティック AA)。
// widthPx で線幅(テクセル)を制御する。x/z 両軸のうち近い方を採用。
float GridLine(float2 relativeXZ, float2 cameraXZ, float spacing, float widthPx)
{
    const float2 c = (relativeXZ + fmod(cameraXZ, spacing)) / spacing;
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

    // ---- ワールドレイの復元。 ----
    // 透視: 原点=カメラ、方向=無限遠点の逆射影(減算なしで桁落ちしない)。
    // 正射影: 方向は一定(全画素平行)で w=0 トリックが使えないため、画素ごとの近平面点を原点に
    // して 2 深度の逆射影から方向を得る(Top ビューの床グリッド等、DCC の正射影ビューで必須)。
    float3 rayOrigin;
    float3 rayDir;
    if (gGridConstants.orthographic > 0.5)
    {
        const float2 ndc = UvToNdc(input.uv);
        const float4 nearPoint = mul(gViewParams.invViewProj, float4(ndc, 1.0, 1.0)); // reverse-Z: near=1
        const float4 midPoint = mul(gViewParams.invViewProj, float4(ndc, 0.5, 1.0));
        rayOrigin = nearPoint.xyz / nearPoint.w;
        rayDir = normalize(midPoint.xyz / midPoint.w - rayOrigin);
    }
    else
    {
        rayOrigin = gViewParams.cameraWorldPos;
        rayDir = CameraRayDirection(gViewParams.invViewProj, input.uv);
    }

    // ---- 地平線フェードを最初に判定する。 ----
    // グレージング角では平面交点 t = -camY/rayY が発散し、以降の全計算(fwidth/log/frac)が
    // 巨大座標で走って fp32 が破綻する。「どうせ見えない」画素は交点を計算する前に棄てる
    // (8bit 出力で量子化 0 になる寄与しか残らない画素も同時に落ちる)。
    const float grazing = abs(rayDir.y); // 0 = 水平(地平線)、1 = 真下
    const float horizonWidth = max(gGridConstants.horizonFade, 1e-3); // 0 設定でも smoothstep の edge0==edge1 を避ける
    const float horizonFade = smoothstep(0.0, horizonWidth, grazing);
    if (horizonFade < 1.0 / 255.0)
    {
        discard;
    }

    // ---- Y=0 平面との交差。平面が背後なら描かない。 ----
    const float t = -rayOrigin.y / rayDir.y;
    if (t <= 0.0)
    {
        discard;
    }
    // 交点はカメラ相対で持つ(絶対ワールド座標はカメラが遠いとき下位桁が消えるため、格子計算
    // には使わない)。透視はレイ原点=カメラで従来と同値。正射影は原点が画素ごとに違うため
    // 「カメラからのオフセット(画面幅程度=小さい)+レイ進行」の形で持つ(位相アンカーは常に
    // カメラ=GridLine の fmod が per-view 定数のままになり、per-pixel fmod の折返しアーティファクトを防ぐ)。
    // 絶対座標が要るのは軸線(x=0 / z=0)判定だけで、そこは hit を使う。
    const float2 relativeHit = (rayOrigin.xz - gViewParams.cameraWorldPos.xz) + rayDir.xz * t;
    const float3 hit = rayOrigin + rayDir * t;

    // ---- 深度テスト(reverse-Z: 大きいほど手前)。交点をクリップへ投影し、ジオメトリより奥なら破棄。 ----
    // クリップ座標は clip(rayOrigin) + t·clip(rayDir) の線形形で求める。巨大な hit を直接
    // viewProj へ掛けると丸め誤差が ULP(hit) に比例して深度比較ごと壊れる(正射影でも同形が成立)。
    DescriptorHandle<Texture2D<float4>> depthHandle = (DescriptorHandle<Texture2D<float4>>)gGridConstants.depthTextureIndex;
    Texture2D<float4> depthTex = depthHandle;
    const float sceneDepth = depthTex.Load(int3(pixel, 0)).x;
    const float4 hitClip = mul(gViewParams.viewProj, float4(rayOrigin, 1.0))
        + mul(gViewParams.viewProj, float4(rayDir, 0.0)) * t;
    if (hitClip.w <= 0.0)
    {
        discard; // カメラ背後
    }
    const float hitDepth = hitClip.z / hitClip.w;
    // 同一平面ジオメトリ(Y=0 に敷かれた路面等)との z ファイト対策: グリッドは解析投影・シーンは
    // ラスタライザと深度の計算経路が違い、厳密比較だと丸め差+TAA ジッタで勝敗が画素ごとに明滅する
    // (路面上に暗い格子線の破線が走る「長方形ノイズ」)。相対イプシロン+深度勾配(グレージング面
    // ほど大きい)ぶんだけ「明確に手前」のときしか描かない=引き分けはジオメトリの勝ち。
    const float depthBias = sceneDepth * 1e-4 + 2.0 * abs(fwidth(sceneDepth));
    if (hitDepth < sceneDepth + depthBias)
    {
        discard; // ジオメトリの方が手前(または同一平面)= グリッドは隠れる
    }

    // ---- 適応レベル(ズームアウト対応)。 ----
    // 固定間隔のままだと、引きの視点でセルがピクセル未満に潰れ、AA 正規化が飽和して面全体が
    // 灰色に塗り潰れる。セルが画面上で細かくなり過ぎたら間隔を段階的に太らせ(細:太の比率を
    // 1 レベルとする)、隣接レベルへクロスフェードで受け渡す。
    //   A = 消えていく細線レベル / B = 現行の太線(次の細線)/ C = 現れてくる次の太線。
    const float footprint = max(length(fwidth(relativeHit)), 1e-12); // 1px が地面上で覆うワールド量
    const float levelRatio = max(gGridConstants.majorSpacing / gGridConstants.minorSpacing, 2.0);
    const float kFadeStartPx = 40.0; // 細線セルがこの px を切ったらフェード開始(1/levelRatio 倍で完全消灯)
    const float kMaxLodLevel = 16.0; // pow(levelRatio, これ) が fp32 で有限に収まる上限(視覚上も十分)
    const float lod = clamp(
        log(footprint * kFadeStartPx / gGridConstants.minorSpacing) / log(levelRatio),
        0.0, kMaxLodLevel);
    const float levelScale = pow(levelRatio, floor(lod));
    const float levelFade = frac(lod); // 0 = A が主役、1 = ワンランク上へ完全移行
    const float spacingA = gGridConstants.minorSpacing * levelScale;
    const float spacingB = spacingA * levelRatio;
    const float spacingC = spacingB * levelRatio;

    // ---- 格子ライン(3 レベル)+ 主軸。強い順に上書きする。 ----
    const float lineA = GridLine(relativeHit, gViewParams.cameraWorldPos.xz, spacingA, gGridConstants.minorLineWidth);
    const float lineB = GridLine(relativeHit, gViewParams.cameraWorldPos.xz, spacingB, gGridConstants.majorLineWidth);
    const float lineC = GridLine(relativeHit, gViewParams.cameraWorldPos.xz, spacingC, gGridConstants.majorLineWidth);
    const float axisX = AxisLine(hit.z, gGridConstants.majorLineWidth); // z=0 に沿う線 → ワールド X 軸
    const float axisZ = AxisLine(hit.x, gGridConstants.majorLineWidth); // x=0 に沿う線 → ワールド Z 軸

    // レベル間の受け渡し: A は minor として消灯、B は major→minor へ色移行、C は major として点灯。
    // フェード完了時(frac が 0 へ巻き戻る瞬間)に B が新しい A、C が新しい B と一致し、見た目が連続する。
    float3 color = gGridConstants.minorColor.rgb;
    float alpha = lineA * gGridConstants.minorColor.a * (1.0 - levelFade);
    {
        const float3 colorB = lerp(gGridConstants.majorColor.rgb, gGridConstants.minorColor.rgb, levelFade);
        const float alphaB = lineB * lerp(gGridConstants.majorColor.a, gGridConstants.minorColor.a, levelFade);
        if (alphaB > alpha)
        {
            color = colorB;
            alpha = alphaB;
        }
    }
    {
        const float alphaC = lineC * gGridConstants.majorColor.a * levelFade;
        if (alphaC > alpha)
        {
            color = gGridConstants.majorColor.rgb;
            alpha = alphaC;
        }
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

    // ---- フェード: 地平線(グレージング角)のみ(係数は冒頭で計算済み)。 ----
    // カメラ距離ベースのフェードは真下が明るい「スポットライト」状の同心ムラになるため使わない。
    // 遠方の線の密度は適応レベル(上記のクロスフェード)が一定に保つ。視線と地面のなす角
    // (rayDir.y の絶対値)で地平線際だけをフェードする(画面上下方向の単調フェード=放射状にならない)。
    alpha *= horizonFade;

    if (alpha <= 0.0)
    {
        discard;
    }

    // プリマルチプライドアルファ(SrcBlend=One, DestBlend=InvSrcAlpha に対応)。
    return float4(color * alpha, alpha);
}
