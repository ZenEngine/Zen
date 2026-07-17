// RhiTests のメッシュシェーダ。DispatchMesh / DispatchMeshIndirect と メッシュ PSO の疎通確認用。
// 画面中央を覆う三角形を 1 枚出し、PS は per-primitive 属性(payload)をそのまま色にする。

struct MeshVertex
{
    float4 position : SV_Position;
    // Slang(2026.5.2)の罠: 頂点構造体が SV_Position **だけ**だと HLSL 出力で `out vertices` 修飾子が
    // 落ちて DXC が弾く。ユーザー定義の varying を 1 つ持たせると正しく出る。
    nointerpolation uint pad : MESH_PAD;
};

struct MeshPrimitive
{
    nointerpolation uint payload : MESH_PAYLOAD;
};

static const float2 kPositions[3] = { float2(-0.8, -0.8), float2(0.8, -0.8), float2(0.0, 0.8) };

[numthreads(3, 1, 1)]
[outputtopology("triangle")]
[shader("mesh")]
void MsTriangle(
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    OutputVertices<MeshVertex, 3> outVertices,
    OutputIndices<uint3, 1> outTriangles,
    OutputPrimitives<MeshPrimitive, 1> outPrimitives)
{
    SetMeshOutputCounts(3, 1);

    const uint thread = groupThreadId.x;
    MeshVertex vertex;
    vertex.position = float4(kPositions[thread], 0.5, 1.0);
    vertex.pad = 0;
    outVertices[thread] = vertex;

    if (thread == 0)
    {
        outTriangles[0] = uint3(0, 1, 2);
        MeshPrimitive primitive;
        primitive.payload = groupId.x + 1; // グループ ID が届いていることの証拠
        outPrimitives[0] = primitive;
    }
}

[shader("pixel")]
float4 PsMeshPayload(MeshVertex vertex, MeshPrimitive primitive) : SV_Target0
{
    // payload=1(グループ 0)→ 赤。グループ ID がそのまま色に出る。
    return float4(float(primitive.payload) / 255.0, 0.0, 0.0, 1.0);
}
