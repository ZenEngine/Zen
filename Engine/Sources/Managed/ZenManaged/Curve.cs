using System.Numerics;

namespace ZenManaged;

/// <summary>
/// カーブ資産(Docs/Design/CurveAsset.md)。フィールドにそのまま置くと hard 参照になり、スクリプト個体が付いた時点で
/// エンジンが自動ロードしてピンする(C++ の <c>TResourcePtr&lt;ResCurveFloat&gt;</c> と同じ):
/// <code>
/// [ZnProperty] public ResCurveFloat Falloff;
/// ...
/// float k = Falloff.Evaluate(elapsed);
/// </code>
/// 評価は毎回 native の評価器(ResCurveFloat::Evaluate)を呼ぶ = エディタで資産を保存すると、再 cook → 再ロードの後の
/// フレームから新しい形で評価される(再ロード中は直前の世代で評価を続ける)。
/// まだロードされていない間は <see cref="Evaluate"/> が既定値(0)を返す。区別したいときは <see cref="TryEvaluate"/>。
/// </summary>
public readonly struct ResCurveFloat(ulong low, ulong high) : IResourceRef<ResCurveFloat>
{
    public static ResourceKind Kind => ResourceKind.ResCurveFloat;
    public static ResCurveFloat FromIds(ulong l, ulong h) => new(l, h);
    public ulong Low { get; } = low;
    public ulong High { get; } = high;
    public bool IsValid => Low != 0 || High != 0;
    public ResourceId<ResCurveFloat> Id => new(Low, High);

    /// <summary>秒で評価する。未ロード・未設定なら 0。</summary>
    public float Evaluate(float seconds) => TryEvaluate(seconds, out float value) ? value : 0.0f;

    /// <summary>秒で評価する。未ロード・未設定・型違いなら false(<paramref name="value"/> は 0)。</summary>
    public unsafe bool TryEvaluate(float seconds, out float value)
    {
        float result = 0;
        bool ok = CurveInterop.Evaluate(Low, High, (uint)Kind, seconds, &result, 1);
        value = result;
        return ok;
    }
}

/// <summary>3 成分カーブ資産(X/Y/Z は独立したキー列)。使い方は <see cref="ResCurveFloat"/> と同じ。</summary>
public readonly struct ResCurveVector(ulong low, ulong high) : IResourceRef<ResCurveVector>
{
    public static ResourceKind Kind => ResourceKind.ResCurveVector;
    public static ResCurveVector FromIds(ulong l, ulong h) => new(l, h);
    public ulong Low { get; } = low;
    public ulong High { get; } = high;
    public bool IsValid => Low != 0 || High != 0;
    public ResourceId<ResCurveVector> Id => new(Low, High);

    /// <summary>秒で評価する。未ロード・未設定なら <see cref="Vector3.Zero"/>。</summary>
    public Vector3 Evaluate(float seconds) => TryEvaluate(seconds, out Vector3 value) ? value : Vector3.Zero;

    public unsafe bool TryEvaluate(float seconds, out Vector3 value)
    {
        float* v = stackalloc float[3];
        bool ok = CurveInterop.Evaluate(Low, High, (uint)Kind, seconds, v, 3);
        value = ok ? new Vector3(v[0], v[1], v[2]) : Vector3.Zero;
        return ok;
    }
}

/// <summary>線形 RGBA カーブ資産(R/G/B/A は独立したキー列)。使い方は <see cref="ResCurveFloat"/> と同じ。</summary>
public readonly struct ResCurveLinearColor(ulong low, ulong high) : IResourceRef<ResCurveLinearColor>
{
    public static ResourceKind Kind => ResourceKind.ResCurveLinearColor;
    public static ResCurveLinearColor FromIds(ulong l, ulong h) => new(l, h);
    public ulong Low { get; } = low;
    public ulong High { get; } = high;
    public bool IsValid => Low != 0 || High != 0;
    public ResourceId<ResCurveLinearColor> Id => new(Low, High);

    /// <summary>秒で評価する(線形色)。未ロード・未設定なら (0,0,0,0)。</summary>
    public Color Evaluate(float seconds) => TryEvaluate(seconds, out Color value) ? value : default;

    public unsafe bool TryEvaluate(float seconds, out Color value)
    {
        float* v = stackalloc float[4];
        bool ok = CurveInterop.Evaluate(Low, High, (uint)Kind, seconds, v, 4);
        value = ok ? new Color(v[0], v[1], v[2], v[3]) : default;
        return ok;
    }
}

internal static unsafe class CurveInterop
{
    /// <summary>native の評価器を呼ぶ(未ロードなら native が読み込みを要求して false)。</summary>
    internal static bool Evaluate(ulong low, ulong high, uint typeId, float seconds, float* output, int count)
    {
        if ((low == 0 && high == 0) || Native.Api.CurveEvaluate == null)
        {
            return false;
        }
        return Native.Api.CurveEvaluate(low, high, typeId, seconds, output, count) == 1;
    }
}
