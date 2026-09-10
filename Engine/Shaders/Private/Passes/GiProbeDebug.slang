// 適応プローブボリュームのデバッグ球(r.GI.ShowProbes)。各プローブ位置にビルボード球を描き、
// そのプローブの SH 放射照度で法線方向に陰影づけする(=焼かれた値がそのまま見える)。
// 球の半径は所属ブリックのプローブ間隔に比例(=細分化レベルが大きさで読める)。
// validity が低いプローブ(壁の中)は赤く表示する。
// 頂点は 6 頂点 × プローブ数の 1 draw(VS がプローブ index → ブリックメタから位置を生成)。
// 遮蔽はシーン深度をターゲットに固定機能の深度テスト(GREATER)+書き込み(球同士の前後も正しくなる)。
import ZnShaders.Scene.PerView;
import ZnShaders.Shading.DeferredCommon;
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(Tonemap と同じ露出解決)

// パス定数(b2)。C++ は生成ミラー(gGiProbeDebugCB)を充填する。
struct GiProbeDebugConstants
{
    uint brickMetaIndex;  // ブリックメタ(float4{origin,spacing} 配列 SRV)
    uint brickMetaOffset; // メタ先頭バイトオフセット(トランジェント内)
    uint poolIndex;       // プローブプール(416B/プローブ: SH9+validity+深度モーメント)
    float radiusScale;    // 球半径 = ブリックのプローブ間隔 × これ

    float3 cameraRightWs; // ビルボード基底(カメラの右/上/カメラへ向かう方向)
    float pad0;
    float3 cameraUpWs;
    float pad1;
    float3 cameraBackWs;  // = 視線の逆(可視半球の法線を作る)
    float pad2;

    // 無効マーカー(赤)を**表示基準**で出すための露出。HDR へ定数色を書くと、露出が上がる場面
    // (屋内など)で相対的に持ち上がり、しきい値なしのブルームが拾って発光して見える。
    // 放射照度そのものはシーン基準のまま(周囲と明るさを比べられることに意味があるため)。
    uint exposureBufferIndex; // 自動露出の状態バッファ SRV(0xFFFFFFFF = 無効)
    float manualExposure;     // 自動露出が無効/Manual のときの線形露出
    float2 pad3;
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

    // プローブ index = brickIndex×64 + x + 4*(y + 4*z)(ProbeBake.CsProbeVolumeBake と同一)。
    const uint brickIndex = probeIndex / 64;
    const uint localIndex = probeIndex % 64;
    const uint3 coord = uint3(localIndex % 4, (localIndex / 4) % 4, localIndex / 16);

    DescriptorHandle<ByteAddressBuffer> metaHandle = (DescriptorHandle<ByteAddressBuffer>)gGiProbeDebug.brickMetaIndex;
    ByteAddressBuffer brickMeta = metaHandle;
    const float4 meta = asfloat(brickMeta.Load4(gGiProbeDebug.brickMetaOffset + brickIndex * 16));

    // 実ベイク位置 = 格子位置 + virtual offset(+152 の half3)。格子位置のまま描くと、押し出された
    // プローブの球が壁の中に(有効な SH を示しながら)表示され、リーク調査を誤誘導する。
    DescriptorHandle<ByteAddressBuffer> poolHandleVs = (DescriptorHandle<ByteAddressBuffer>)gGiProbeDebug.poolIndex;
    ByteAddressBuffer poolVs = poolHandleVs;
    const uint2 packedOffset = poolVs.Load2(probeIndex * 416 + 152);
    const float3 probeOffset = float3(
        f16tof32(packedOffset.x & 0xFFFF), f16tof32(packedOffset.x >> 16), f16tof32(packedOffset.y & 0xFFFF));
    const float3 center = meta.xyz + float3(coord) * meta.w + probeOffset;
    const float radius = max(meta.w * gGiProbeDebug.radiusScale, 0.03);
    const float3 worldPos = center
        + (gGiProbeDebug.cameraRightWs * corner.x + gGiProbeDebug.cameraUpWs * corner.y) * radius;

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

    const uint byteAddress = input.probeIndex * 416;
    const float3 irradiance = EvaluateIrradianceShAt(gGiProbeDebug.poolIndex, byteAddress, n);

    // validity が低い(壁の中)プローブは赤で明示(サンプリングから除外されていることが見える)。
    DescriptorHandle<ByteAddressBuffer> poolHandle = (DescriptorHandle<ByteAddressBuffer>)gGiProbeDebug.poolIndex;
    ByteAddressBuffer pool = poolHandle;
    const float validity = asfloat(pool.Load(byteAddress + 144));
    // トーンマップ後に一定の明るさへ落ちるよう、現在の露出で割ってから書く。
    const float exposure = ResolveExposure(gGiProbeDebug.exposureBufferIndex, gGiProbeDebug.manualExposure);
    const float3 invalidMarker = float3(0.35, 0.02, 0.02) / max(exposure, 1.0e-8);
    const float3 color = lerp(invalidMarker, irradiance, smoothstep(0.25, 0.6, validity));
    return float4(color, 1.0);
}
