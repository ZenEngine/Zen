namespace ZenEditor.Core.Assets
{
    /// <summary>アセットの安定した同一性。保存・参照・リインポートの出力追跡に使う。</summary>
    public readonly record struct AssetId(string Value)
    {
        public bool IsEmpty => string.IsNullOrEmpty(Value);
        public override string ToString() => Value;
    }

    /// <summary>アセット種別の同一性("Texture2D" / "World" 等)。型メタの引き当てキー。</summary>
    public readonly record struct AssetTypeId(string Value)
    {
        public bool IsEmpty => string.IsNullOrEmpty(Value);
        public override string ToString() => Value;
    }
}
