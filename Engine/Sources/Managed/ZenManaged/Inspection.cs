namespace ZenManaged;

/// <summary>
/// 観測用の状態(Docs/Design/GameVerificationLoop.md §5.1)。付けたフィールド/プロパティ(計算プロパティ可)は
/// <c>game.state</c> のスナップショットに出る。**ハッシュには入らない**ので、表示項目を増やしても再現性の判定は変わらない。
/// <see cref="Component"/> 派生と、<see cref="GameSession.GetState{T}"/> / <see cref="Participant.GetState{T}"/> の型に付けられる。
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class InspectableAttribute : Attribute
{
}

/// <summary>
/// 再現性の判定に使う状態(Docs/Design/GameVerificationLoop.md §5.2)。付けたフィールド/プロパティはスナップショットの
/// **ハッシュ対象**に入る(<see cref="InspectableAttribute"/> を含意する = 必ず見える)。設計値(<c>[ZnProperty]</c>)ではなく、
/// シミュレーションで変わる値(HP・残弾・状態機械の状態)に付ける。値は number / bool / string / enum / Vector / Quaternion。
/// </summary>
[AttributeUsage(AttributeTargets.Field | AttributeTargets.Property)]
public sealed class SimStateAttribute : Attribute
{
}
