// 実数 SH(球面調和)基底の正典。SH9(L0..L2)の係数順はプローブ/スカイライトの
// ストレージ規約そのもの: 書く側(ProbeBake / SkyLightCapture)と読む側
// (DeferredCommon.EvaluateIrradianceShAt)が必ずこの同一順を共有する。
// ローカル再定義は禁止(順がズレると GI が静かに壊れる)。
module "ZnShaders.Core.Sh";

// SH9 基底(L0..L2)。n は正規化済みの方向。
public void ShBasis(float3 n, out float y[9])
{
    y[0] = 0.282095;
    y[1] = 0.488603 * n.y;
    y[2] = 0.488603 * n.z;
    y[3] = 0.488603 * n.x;
    y[4] = 1.092548 * n.x * n.y;
    y[5] = 1.092548 * n.y * n.z;
    y[6] = 0.315392 * (3.0 * n.z * n.z - 1.0);
    y[7] = 1.092548 * n.x * n.z;
    y[8] = 0.546274 * (n.x * n.x - n.y * n.y);
}
