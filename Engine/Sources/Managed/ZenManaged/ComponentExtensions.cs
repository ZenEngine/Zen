using System.Diagnostics.CodeAnalysis;

namespace ZenManaged;

/// <summary>
/// コンポーネント参照を使う前の**標準の確認**。
///
/// <para>
/// 参照(<c>[ZnProperty] public PointLightComponent? Target;</c> や <see cref="Entity.GetComponent{T}"/> の結果)には
/// 2 つの「使えない」状態がある:
/// <list type="bullet">
/// <item><c>null</c> = **何も指していない**(未設定 / 値を適用した時点で相手が居なかった)</item>
/// <item>非 null だが <see cref="Component.IsValid"/> が偽 = **指していた相手が消えた**(コンポーネントが外された /
/// エンティティが破棄された / スクリプトが取り外された)。ラッパーは安全なまま残り、get は既定値・set は無視になる</item>
/// </list>
/// <see cref="IsAlive"/> はこの両方を 1 回で確かめる。
/// </para>
///
/// <para>
/// 破棄済みを <c>null</c> に見せる仕組み(<c>==</c> のオーバーロード)は**持たない**: <c>is null</c> / <c>?.</c> / <c>??</c> が
/// <c>== null</c> と食い違う罠を作らないため。これはただの拡張メソッドで、<c>Target is { IsValid: true }</c> と同じ意味
/// (レシーバが null でも呼べるよう拡張メソッドにしてある。インスタンスメンバの <see cref="Component.IsValid"/> は null では呼べない)。
/// </para>
///
/// <code>
/// if (Target.IsAlive())
/// {
///     Target.Intensity = 5000.0f;   // ここでは Target は非 null として扱われる
/// }
/// </code>
/// </summary>
public static class ComponentExtensions
{
    /// <summary>参照が何かを指していて、かつ相手が今も生きているか。</summary>
    public static bool IsAlive([NotNullWhen(true)] this Component? component)
        => component is { IsValid: true };
}
