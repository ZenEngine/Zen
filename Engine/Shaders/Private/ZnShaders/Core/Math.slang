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