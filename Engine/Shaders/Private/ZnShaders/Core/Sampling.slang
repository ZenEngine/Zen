// 低食い違い量列(準モンテカルロ)のサンプリングユーティリティ。
// IBL プリフィルタ / EnvBRDF LUT などの積分パスが共有する。
module "ZnShaders.Core.Sampling";

// Van der Corput 基数反転(基数 2)。ビット反転で [0,1) の低食い違い量列を得る。
public float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16) | (bits >> 16);
    bits = ((bits & 0x55555555u) << 1) | ((bits & 0xAAAAAAAAu) >> 1);
    bits = ((bits & 0x33333333u) << 2) | ((bits & 0xCCCCCCCCu) >> 2);
    bits = ((bits & 0x0F0F0F0Fu) << 4) | ((bits & 0xF0F0F0F0u) >> 4);
    bits = ((bits & 0x00FF00FFu) << 8) | ((bits & 0xFF00FF00u) >> 8);
    return float(bits) * 2.3283064365386963e-10; // / 0x100000000
}

// Hammersley 点列(i 番目 / count 点)。x = 等間隔、y = 基数反転。
public float2 Hammersley(uint i, uint count)
{
    return float2(float(i) / float(count), RadicalInverseVdC(i));
}
