// 数学定数と小さな純関数の正典。PI 系はここだけで定義し、各パスでローカル再定義しない
// (kFooPi のような別名を作らず import する)。
module "ZnShaders.Core.Math";

public static const float PI = 3.14159265358979323846;
public static const float INV_PI = 0.31830988618379067154;
public static const float HALF_PI = 1.57079632679489662;
public static const float TWO_PI = 6.28318530717958648;

public float Pow5(float x)
{
    float x2 = x * x;
    return x2 * x2 * x;
}

// [oldMin, oldMax] → [newMin, newMax] の線形再マップ(入力は saturate でクランプ)。
public float Remap(float value, float oldMin, float oldMax, float newMin, float newMax)
{
    return newMin + (saturate((value - oldMin) / (oldMax - oldMin)) * (newMax - newMin));
}

// Henyey-Greenstein 位相関数(1/4π 正規化。∫_sphere = 1)。cosTheta = dot(視線方向, 光→散乱点の方向)。
// 雲・froxel フォグなど参加媒質の共通位相。Cornette-Shanks が要る大気側は SkyAtmosphere.Common。
public float HenyeyGreensteinPhase(float cosTheta, float g)
{
    const float g2 = g * g;
    const float denom = 1.0 + g2 - 2.0 * g * cosTheta;
    const float r = rsqrt(max(denom, 0.0001));
    return (1.0 - g2) * r * r * r * (0.25 * INV_PI);
}

/** 複素数の積(float2 = (実部, 虚部))。 */
public float2 ComplexMul(float2 a, float2 b)
{
    return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}
