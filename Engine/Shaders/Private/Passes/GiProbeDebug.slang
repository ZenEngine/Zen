// プローブボリュームのデバッグ球(r.GI.ShowProbes)。各プローブ位置にビルボード球を描き、
// そのプローブの SH 放射照度で法線方向に陰影づけする(=焼かれた値がそのまま見える)。
// 頂点は 6 頂点 × プローブ数の 1 draw(VS がプローブ index から位置を生成)。
// 遮蔽はシーン深度をターゲットに固定機能の深度テスト(GREATER)+書き込み(球同士の前後も正しくなる)。
import ZnShaders.Scene.PerView;
import ZnShaders.Shading.DeferredCommon;

// パス定数(b2)。C++ は生成ミラー(gGiProbeDebugCB)を充填する。
struct GiProbeDebugConstants
{
    float3 gridOriginWs;
    uint gridCountX;
    float3 gridSpacingWs;
    uint gridCountY;

    uint gridCountZ;
    uint atlasIndex;      // SH9 アトラス(raw SRV)
    uint pad3;
    float sphereRadiusWs; // 球の半径(ワールド)

    float3 cameraRightWs; // ビルボード基底(カメラの右/上/カメラへ向かう方向)
    float pad0;
    float3 cameraUpWs;
    float pad1;
    float3 cameraBackWs;  // = 視線の逆(可視半球の法線を作る)
    float pad2;
};
ConstantBuffer<GiProbeDebugConstants> gGiProbeDebug : register(b2);

struct ProbeDebugVsOut
{
    float4 position : SV_Position;
    float2 quadUv : TEXCOORD0;   // -1..1(球のローカル)
    uint probeIndex : TEXCOORD1;
};

// クアッドの 2 三角形(6 頂点)の -1..1 コーナー。
static const float2 kQuadCorners[6] = {
    float2(-1, -1), float2(1, -1), float2(-1, 1),
    float2(-1, 1), float2(1, -1), float2(1, 1),
};

[shader("vertex")]
ProbeDebugVsOut VsGiProbeDebug(uint vertexId : SV_VertexID)
{
    const uint probeIndex = vertexId / 6;
    const float2 corner = kQuadCorners[vertexId % 6];

    uint3 coord;
    coord.x = probeIndex % gGiProbeDebug.gridCountX;
    coord.y = (probeIndex / gGiProbeDebug.gridCountX) % gGiProbeDebug.gridCountY;
    coord.z = probeIndex / (gGiProbeDebug.gridCountX * gGiProbeDebug.gridCountY);

    const float3 center = gGiProbeDebug.gridOriginWs + float3(coord) * gGiProbeDebug.gridSpacingWs;
    const float3 worldPos = center
        + (gGiProbeDebug.cameraRightWs * corner.x + gGiProbeDebug.cameraUpWs * corner.y) * gGiProbeDebug.sphereRadiusWs;

    ProbeDebugVsOut output;
    output.position = mul(gViewParams.viewProj, float4(worldPos, 1.0));
    output.quadUv = corner;
    output.probeIndex = probeIndex;
    return output;
}

[shader("pixel")]
float4 PsGiProbeDebug(ProbeDebugVsOut input) : SV_Target0
{
    // クアッド内の円で球を切り出す(遮蔽は固定機能の深度テストが行う)。
    const float r2 = dot(input.quadUv, input.quadUv);
    if (r2 > 1.0)
    {
        discard;
    }

    // 可視半球の法線(カメラ基底)。
    const float w = sqrt(saturate(1.0 - r2));
    const float3 n = normalize(
        gGiProbeDebug.cameraRightWs * input.quadUv.x
        + gGiProbeDebug.cameraUpWs * input.quadUv.y
        + gGiProbeDebug.cameraBackWs * w);

    const float3 irradiance = EvaluateIrradianceShAt(gGiProbeDebug.atlasIndex, input.probeIndex * 144, n);
    return float4(irradiance, 1.0);
}
