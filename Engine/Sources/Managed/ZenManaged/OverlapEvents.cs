using System.Runtime.InteropServices;

namespace ZenManaged;

/// <summary>重なりの End の理由(Docs/Design/OverlapEvents.md §1.5 c)。</summary>
public enum OverlapEndReason : byte
{
    /// <summary>Begin(終わりではない)。</summary>
    None = 0,
    /// <summary>離れた。</summary>
    Left,
    /// <summary>相手(または受け手)の Entity が消えた。</summary>
    Destroyed,
    /// <summary>Collider / キャラクターのコンポーネントだけが外れた(Entity は残っている)。</summary>
    Detached,
    /// <summary>通知を切った・衝突チャネルの関係が Overlap でなくなった。</summary>
    SettingsChanged,
}

/// <summary>
/// 重なりのイベント(Docs/Design/OverlapEvents.md §4)。組 = 受け手の Collider × 相手(Collider またはキャラクター)。無向で 1 つ
/// (両方が受け手ならハンドルの小さい方が <see cref="Receiver"/>)。自分が受け手側か相手側かは <see cref="Receiver"/> の Entity で分かる。
/// ハンドルは失効していることがある(先に消えた相手の Begin / End も届く)= 生存は <c>IsAlive</c> / <c>IsValid</c> で確かめる。
/// </summary>
public readonly struct OverlapEvent
{
    internal OverlapEvent(in OverlapEventNative native)
    {
        Receiver = new ComponentHandle(new Entity(native.ReceiverEntity), native.ReceiverComponent);
        Other = new ComponentHandle(new Entity(native.OtherEntity), native.OtherComponent);
        OtherIsCharacter = native.OtherIsCharacter != 0;
        IsBegin = native.Begin != 0;
        Initial = native.Initial != 0;
        PassedThrough = native.PassedThrough != 0;
        EndReason = (OverlapEndReason)native.EndReason;
    }

    /// <summary>受け手の Collider(Entity + 個体)。</summary>
    public ComponentHandle Receiver { get; }
    /// <summary>相手の Collider、または <see cref="OtherIsCharacter"/> なら CharacterControllerComponent。</summary>
    public ComponentHandle Other { get; }
    /// <summary>相手が仮想キャラクター(CharacterControllerComponent)か。</summary>
    public bool OtherIsCharacter { get; }
    /// <summary>true = Begin / false = End。</summary>
    public bool IsBegin { get; }
    /// <summary>両方がそろった最初のステップ(生成・結線・play 開始の直後)から重なっていた Begin。ゴールなどは印で無視できる。</summary>
    public bool Initial { get; }
    /// <summary>掃きでだけ当たった(高速で通り抜けた)。今は常に false(OverlapEvents.md O2)。</summary>
    public bool PassedThrough { get; }
    /// <summary>End の理由(Begin では None)。</summary>
    public OverlapEndReason EndReason { get; }

    /// <summary>受け手の Entity。</summary>
    public Entity ReceiverEntity => Receiver.Entity;
    /// <summary>相手の Entity。</summary>
    public Entity OtherEntity => Other.Entity;

    /// <summary>この Entity から見た相手(受け手側なら相手、相手側なら受け手)。どちらでもなければ default。</summary>
    public Entity Counterpart(Entity self)
        => self.Equals(Receiver.Entity) ? Other.Entity : self.Equals(Other.Entity) ? Receiver.Entity : default;

    public override string ToString()
        => $"{(IsBegin ? "Begin" : $"End({EndReason})")} {Receiver} x {Other}{(OtherIsCharacter ? " (character)" : string.Empty)}{(Initial ? " initial" : string.Empty)}";
}
