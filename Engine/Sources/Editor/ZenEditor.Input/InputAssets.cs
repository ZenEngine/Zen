using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Input
{
    /// <summary>アクションの値型。数値は C++ input::InputActionValueType と同じ並び(product に uint8 で焼く契約)。</summary>
    public enum InputValueType : byte
    {
        Bool = 0,
        Axis1D = 1,
        Axis2D = 2,
        Axis3D = 3,
    }

    /// <summary>修飾子の種類。数値は C++ input::ModifierKind と同じ並び。</summary>
    public enum InputModifierKind : byte
    {
        None = 0,
        NegateX = 1,
        /// <summary>軸別デッドゾーン(P0=閾値)。トリガー等の 1D 向け。</summary>
        DeadZone = 2,
        /// <summary>定数倍(P0)。</summary>
        Scale = 3,
        /// <summary>放射状デッドゾーン(P0=下限, P1=上限)。スティックの 2D はこちら。</summary>
        DeadZoneRadial = 4,
        /// <summary>X と Y の入れ替え(1D コントロールを Y 成分へ流す: W/S → Move.y)。</summary>
        SwizzleYX = 5,
    }

    /// <summary>トリガーの種類。数値は C++ input::TriggerKind と同じ並び。</summary>
    public enum InputTriggerKind : byte
    {
        Down = 0,
        Pressed = 1,
        Released = 2,
        /// <summary>長押し(Duration 秒保持で Triggered)。</summary>
        Hold = 3,
        /// <summary>短押し(Duration 秒以内に離すと Triggered)。</summary>
        Tap = 4,
    }

    /// <summary>
    /// 入力アクション('INPA')。名前(C# が Input.GetAction(name) で引く)と値型だけを持つ。
    /// 同一性はアセット Guid=名前を変えても参照は壊れない。product は持たず、参照する InputMappingContext の
    /// cook が名前と型を畳む(Include 依存=このアセットを編集すると参照元が再 cook される)。
    /// </summary>
    [AssetType("Zen.InputAction")]
    public sealed class InputActionAsset : Asset
    {
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public InputValueType ValueType { get; set; } = InputValueType.Bool;
    }

    public sealed class InputModifierEntry
    {
        [ZnProperty] public InputModifierKind Kind { get; set; } = InputModifierKind.None;
        [ZnProperty] public float P0 { get; set; }
        [ZnProperty] public float P1 { get; set; }
    }

    public sealed class InputTriggerEntry
    {
        [ZnProperty] public InputTriggerKind Kind { get; set; } = InputTriggerKind.Down;
        /// <summary>作動閾値。WASD/スティックを同じアクションへ合成するときは Down + 0 を明示する。</summary>
        [ZnProperty] public float Threshold { get; set; } = 0.5f;
        /// <summary>Hold=発火までの保持秒 / Tap=離し猶予秒。</summary>
        [ZnProperty] public float Duration { get; set; } = 0.3f;
    }

    /// <summary>バインド 1 本(コントロール → アクション)。</summary>
    public sealed class InputBindingEntry
    {
        [ZnProperty] public HardAssetId<InputActionAsset> Action { get; set; }

        /// <summary>
        /// コントロール名: <c>Key.W</c> / <c>Mouse.Right</c> / <c>MouseAxis.X</c> / <c>Gamepad.FaceDown@1</c> /
        /// <c>GamepadAxis.LeftX</c>。文法の真実は C++ input::ParseControlId(cook は文字列のまま焼き、ロード時に検査)。
        /// </summary>
        [ZnProperty] public string Control { get; set; } = string.Empty;

        [ZnProperty] public float ScaleX { get; set; } = 1.0f;
        [ZnProperty] public float ScaleY { get; set; } = 1.0f;
        [ZnProperty] public float ScaleZ { get; set; } = 1.0f;
        [ZnProperty] public List<InputModifierEntry> Modifiers { get; set; } = new();
        [ZnProperty] public List<InputTriggerEntry> Triggers { get; set; } = new();
        /// <summary>このコントロールを低優先度のコンテキストへ流さない(既定 true)。</summary>
        [ZnProperty] public bool Consume { get; set; } = true;
    }

    /// <summary>
    /// 入力マッピングコンテキスト('INMC')。priority と bindings。積み降ろしの単位で、所有者(チーム/機能)ごとに
    /// フォルダを分けられる。実行開始時に積むかどうかはこのアセットではなく、レベル/プレハブの
    /// PlayerInputComponent が決める(Docs/Design/Input.md)。
    /// </summary>
    [AssetType("Zen.InputMappingContext")]
    public sealed class InputMappingContextAsset : Asset
    {
        /// <summary>C# Input.SetContextActive(name) の名前。空ならアセットファイル名を cook が使う。</summary>
        [ZnProperty] public string Name { get; set; } = string.Empty;
        [ZnProperty] public int Priority { get; set; }
        [ZnProperty] public List<InputBindingEntry> Bindings { get; set; } = new();
    }

    public sealed class InputActionFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;
        public Asset Create(object? options) => new InputActionAsset();
    }

    public sealed class InputMappingContextFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;
        public Asset Create(object? options) => new InputMappingContextAsset();
    }
}
