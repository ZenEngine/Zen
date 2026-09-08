// 八面体インポスタ(Foliage.md M6)。遠景の木を「カメラ正対の 1 枚板 + 方向別アトラス」で描く。
//  - アトラス: 上半球の hemi-octahedral 写像を N×N セルに分割(セル = 1 視線方向の GBuffer 焼き込み:
//    albedo+coverage / 木ローカル法線 oct)。焼きは既存の VisBuffer パス(cull→raster→resolve)を正射影で回す。
//  - 描画: MeshletScene の範囲に **unit quad メッシュ**のインスタンスとして置き(フラグ kMeshletInstanceFlagImpostor)、
//    メッシュレット経路の全消費者(HW/SW ラスタ・リゾルブ)が ApplyImpostorVertex で「頂点をカメラ正対の板へ、
//    UV を視線方向のセルへ」写す(風の ApplyFoliageWind と同じ「エンジン側頂点フック」)。
//  - 影: quad は Masked(アルファテスト)なのでメッシュレット影から除外される = インポスタは影を落とさない(v1)。
module "ZnShaders.Scene.FoliageImpostor";

import ZnShaders.Scene.MeshletGpuScene;

public static const uint kMeshletInstanceFlagImpostor = 0x40;   // このインスタンスは unit quad のインポスタ
public static const uint kMeshletInstanceFlagInvertFade = 0x80; // 距離フェードのディザを反転(メッシュ↔インポスタの補完)

// 上半球 → [0,1]²(hemi-octahedral)。d.y >= 0 前提(負なら 0 へクランプ = 地表すれすれ)。
public float2 HemiOctEncode(float3 d)
{
    d.y = max(d.y, 0.0);
    const float3 n = d / max(abs(d.x) + abs(d.y) + abs(d.z), 1e-6);
    // (x,z) を 45 度回転して正方に敷き詰める。
    return float2(n.x + n.z, n.x - n.z) * 0.5 + 0.5;
}
public float3 HemiOctDecode(float2 uv)
{
    const float2 f = uv * 2.0 - 1.0;
    const float x = (f.x + f.y) * 0.5;
    const float z = (f.x - f.y) * 0.5;
    const float y = 1.0 - abs(x) - abs(z);
    return normalize(float3(x, max(y, 0.0), z));
}

/**
* インポスタ頂点フック。quad ローカル (x,y) ∈ [-0.5, 0.5]²(z=0)を、木の境界球の直径の板としてカメラへ正対させ、
* 視線方向(木ローカル = インスタンス回転の逆)で選んだアトラスセルの UV を返す。
* column0..2 = インスタンス行列の列(RotY(yaw)·scale)、bounds = 木の境界球(ローカル)、cameraPos = ワールド。
* 出力の位置は**ローカル**(呼び側が TransformPoint で行列を掛ける)。
*/
public float3 ApplyImpostorVertex(float3 column0, float3 column1, float3 column2, float3 column3, float4 bounds,
    uint flags, float3 cameraPos, uint viewsPerAxis, float3 positionLocal, inout float2 uv)
{
    if ((flags & kMeshletInstanceFlagImpostor) == 0)
    {
        return positionLocal;
    }
    // ワールドでの木の中心と、カメラへの方向。
    const float3 centerWorld = column0 * bounds.x + column1 * bounds.y + column2 * bounds.z + column3;
    float3 toCamera = cameraPos - centerWorld;
    const float toCameraLength = max(length(toCamera), 1e-3);
    toCamera /= toCameraLength;
    // 板の基底(ワールド)。上は世界 Y を優先(木は立っている)= 円筒ビルボードに近い見え方だが、真上からも破綻しない。
    float3 up = float3(0.0, 1.0, 0.0);
    float3 right = cross(up, toCamera);
    const float rightLength = length(right);
    right = rightLength > 1e-4 ? right / rightLength : float3(1.0, 0.0, 0.0);
    up = normalize(cross(toCamera, right));
    const float scale = max(max(length(column0), length(column1)), length(column2));
    const float diameter = 2.0 * bounds.w * scale;
    const float3 worldPos = centerWorld + right * (positionLocal.x * diameter) + up * (positionLocal.y * diameter);
    // ワールド → ローカル(呼び側が同じ行列を掛け戻す)。回転+一様スケールの逆 = 転置 / scale²。
    const float3 rel = worldPos - column3;
    const float invScaleSq = 1.0 / max(scale * scale, 1e-8);
    const float3 local = float3(dot(column0, rel), dot(column1, rel), dot(column2, rel)) * invScaleSq;

    // 視線方向を木ローカルへ(回転の逆)→ 上半球セル。
    const float3 viewLocal = normalize(float3(dot(column0, toCamera), dot(column1, toCamera), dot(column2, toCamera)));
    const float2 cellUv = HemiOctEncode(viewLocal);
    const float n = float(max(viewsPerAxis, 1u));
    const float2 cell = min(floor(cellUv * n), n - 1.0);
    const float2 inCell = saturate(positionLocal.xy + 0.5);
    uv = (cell + inCell) / n;
    return local;
}

public float3 ApplyImpostorVertexInstance(MeshletInstanceRecord instance, float3 cameraPos, uint viewsPerAxis,
    float3 positionLocal, inout float2 uv)
{
    return ApplyImpostorVertex(instance.column0.xyz, instance.column1.xyz, instance.column2.xyz, instance.column3.xyz,
        instance.boundsCenterRadius, instance.flags, cameraPos, viewsPerAxis, positionLocal, uv);
}
