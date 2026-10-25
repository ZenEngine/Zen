using System.Numerics;

namespace ZenManaged;

/// <summary>
/// デバッグ描画(線・球・箱・矢印)。**最初の引数は World**(<see cref="WorldContext"/>。Component / Entity をそのまま渡せる)。
/// 線はその World の描画シーンにだけ出る = ゲーム / PIE / 編集 / プレビュー / サムネイルの World に混ざらない
/// (Docs/Design/DebugDraw.md)。
/// <para><paramref name="seconds"/> = 出しておく秒数(0 = そのフレーム限り)。固定ステップ(FixedStep)から
/// 呼んでも、秒を指定すれば描画のフレームまで残る(0 のままだと、固定ステップが走らなかったフレームでは消える)。
/// 色は linear RGBA。<paramref name="depthTest"/>=false で物の陰でも見える。</para>
/// <para>戻り値: 積んだら true。その World に描画が無い(サーバー等)・World を指していない(壊れた World を含む)と false。
/// 呼び出しはゲームスレッド(Update 位相)。</para>
/// </summary>
public static class DebugDraw
{
    private const int ShapeLine = 0;
    private const int ShapeSphere = 1;
    private const int ShapeBox = 2;
    private const int ShapeArrow = 3;

    /// <summary>白(既定の色)。</summary>
    public static readonly Vector4 White = new(1.0f, 1.0f, 1.0f, 1.0f);

    /// <summary>a から b への線分。</summary>
    public static unsafe bool Line(WorldContext world, in Vector3 a, in Vector3 b, in Vector4 color,
        float seconds = 0.0f, bool depthTest = true)
    {
        float* p = stackalloc float[6] { a.X, a.Y, a.Z, b.X, b.Y, b.Z };
        return Submit(world, ShapeLine, p, color, seconds, depthTest);
    }

    /// <summary>球(3 つの大円の線)。</summary>
    public static unsafe bool Sphere(WorldContext world, in Vector3 center, float radius, in Vector4 color,
        float seconds = 0.0f, bool depthTest = true)
    {
        float* p = stackalloc float[4] { center.X, center.Y, center.Z, radius };
        return Submit(world, ShapeSphere, p, color, seconds, depthTest);
    }

    /// <summary>箱(中心・各軸の半分の大きさ・回転。12 辺)。</summary>
    public static unsafe bool Box(WorldContext world, in Vector3 center, in Vector3 halfExtents, in Quaternion rotation,
        in Vector4 color, float seconds = 0.0f, bool depthTest = true)
    {
        float* p = stackalloc float[10]
        {
            center.X, center.Y, center.Z, halfExtents.X, halfExtents.Y, halfExtents.Z,
            rotation.X, rotation.Y, rotation.Z, rotation.W,
        };
        return Submit(world, ShapeBox, p, color, seconds, depthTest);
    }

    /// <summary>回転しない箱。</summary>
    public static bool Box(WorldContext world, in Vector3 center, in Vector3 halfExtents, in Vector4 color,
        float seconds = 0.0f, bool depthTest = true)
        => Box(world, center, halfExtents, Quaternion.Identity, color, seconds, depthTest);

    /// <summary>from から to への矢印(先端に矢じり)。</summary>
    public static unsafe bool Arrow(WorldContext world, in Vector3 from, in Vector3 to, in Vector4 color,
        float seconds = 0.0f, bool depthTest = true)
    {
        float* p = stackalloc float[6] { from.X, from.Y, from.Z, to.X, to.Y, to.Z };
        return Submit(world, ShapeArrow, p, color, seconds, depthTest);
    }

    private static unsafe bool Submit(WorldContext world, int shape, float* parameters, in Vector4 color,
        float seconds, bool depthTest)
    {
        if (!world.IsValid || Native.Api.DebugDraw == null)
        {
            return false;
        }
        float* rgba = stackalloc float[4] { color.X, color.Y, color.Z, color.W };
        return Native.Api.DebugDraw(world.Id, shape, parameters, rgba, seconds, depthTest ? 1 : 0) == 1;
    }
}
