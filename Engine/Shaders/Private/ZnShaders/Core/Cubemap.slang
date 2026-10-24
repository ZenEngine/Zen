// キューブマップの面 → 方向の正典(D3D の面順 +X, −X, +Y, −Y, +Z, −Z・面内座標の向きも D3D の規約)。
// 空のキャプチャ・反射プローブのキャプチャが共有する(写しを持たない)。
module "ZnShaders.Core.Cubemap";

/** 面 face の面内座標 st ∈ [−1, 1]² の方向(正規化しない)。 */
public float3 CubeFaceDirection(uint face, float2 st)
{
    switch (face)
    {
    case 0: return float3( 1.0, -st.y, -st.x); // +X
    case 1: return float3(-1.0, -st.y,  st.x); // -X
    case 2: return float3( st.x,  1.0,  st.y); // +Y
    case 3: return float3( st.x, -1.0, -st.y); // -Y
    case 4: return float3( st.x, -st.y,  1.0); // +Z
    default: return float3(-st.x, -st.y, -1.0); // -Z
    }
}

/** 面 face のテクスチャ座標 uv ∈ [0, 1]² の単位方向。 */
public float3 CubeFaceDirectionFromUv(uint face, float2 uv)
{
    return normalize(CubeFaceDirection(face, uv * 2.0 - 1.0));
}
