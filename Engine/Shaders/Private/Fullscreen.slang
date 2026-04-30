struct VSInput
{
    float2 pos : POSITION; // 入力頂点（例: {-1, -1}, {-1, 1} ...）
    float2 uv : TEXCOORD0; // UV座標
};

struct VSOutput
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VSOutput vertexMain(VSInput input)
{
    VSOutput output;
    output.position = float4(input.pos, 0.0, 1.0);
    output.uv = input.uv;
    return output;
}