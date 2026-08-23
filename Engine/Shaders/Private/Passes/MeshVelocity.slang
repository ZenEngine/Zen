// 動的メッシュの velocity パス(TAA 用)。transform が前フレームから変わったインスタンスだけを
// G-Buffer の後に depth EQUAL(書き込み無し)で描き、UV 空間モーションを R16G16_Float へ書く。
// 静的ピクセル(velocity=0)は TAA resolve が depth+prevViewProj のカメラ再投影でカバーする。
// velocity は**ジッタ除去済み**の NDC 差分から出す(ジッタ差がモーションに混入しないように)。
import ZnShaders.Scene.PerView;
import ZnShaders.Scene.MeshVertex;

// b0: 専用 push 定数(136B = 34 dword)。G-Buffer packet は再利用しない(専用収集)ため独自レイアウト。
// C++ MeshFeature::CollectVelocityPackets の生成ミラー(MeshVelocity.*.g.h)と一致。
cbuffer VelocityPushConstants : register(b0)
{
    float4x4 gModel;           // 現フレームの model→world
    float4x4 gPrevModel;       // 前フレームの model→world
    uint gVertexBufferIndex;   // bindless 頂点バッファ(raw SRV)
    uint gVertexOffsetBytes;
    uint gPad0;                // Matrix44f(alignas 16)の C++ 側 sizeof=144 と一致させる明示パッド
    uint gPad1;                // → 144B = 36 dword = MaxPushConstantDwords ちょうど
};

struct VelocityVsOut
{
    float4 position : SV_Position;
    float4 curClip : TEXCOORD0;  // ジッタ除去済みの現クリップ座標
    float4 prevClip : TEXCOORD1; // 前フレームのクリップ座標(prevViewProj は unjittered)
};

[shader("vertex")]
VelocityVsOut VsMeshVelocity(uint vertexId : SV_VertexID)
{
    DescriptorHandle<ByteAddressBuffer> handle = (DescriptorHandle<ByteAddressBuffer>)gVertexBufferIndex;
    ByteAddressBuffer vertices = handle;
    const uint base = gVertexOffsetBytes + vertexId * kMeshVertexStrideBytes; // 32B = pos3 + normal3 + uv2
    const float3 localPosition = LoadMeshVertexPosition(vertices, base);

    VelocityVsOut output;
    const float4 worldPos = mul(gModel, float4(localPosition, 1.0));
    output.position = mul(gViewParams.viewProj, worldPos); // ラスタライズはジッタ入り(G-Buffer と深度一致 = EQUAL が通る)
    output.curClip = output.position;
    output.curClip.xy -= gViewParams.jitter * output.curClip.w; // unjitter(viewProj に足したぶんを引く)
    output.prevClip = mul(gViewParams.prevViewProj, mul(gPrevModel, float4(localPosition, 1.0)));
    return output;
}

[shader("pixel")]
float2 PsMeshVelocity(VelocityVsOut input) : SV_Target0
{
    // 前フレームでカメラ背面(w<=0)= スクリーン上の前位置が定義できない。clamp 除算だと符号反転した
    // NDC が偶然画面内に着地して誤った履歴を混ぜ得るし、velocity=0 だと TAA の静的経路(カメラ再投影)
    // が同じ理由で失敗して同位置履歴=ゴーストになる。棄却が保証される画面外センチネルを書く
    // (prevUv = uv - velocity が常に [0,1] 外 → TAA が disocclusion として履歴を捨てる)。
    if (input.prevClip.w <= 1e-6)
    {
        return float2(2.0, 2.0);
    }
    const float2 curNdc = input.curClip.xy / input.curClip.w;
    const float2 prevNdc = input.prevClip.xy / input.prevClip.w;
    // UV 空間の移動量(prevUv = uv - velocity で引けるよう cur - prev)。NDC→UV は y 反転 ×0.5。
    return (curNdc - prevNdc) * float2(0.5, -0.5);
}
