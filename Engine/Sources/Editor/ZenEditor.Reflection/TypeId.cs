namespace ZenEditor.Reflection
{
    /// <summary>
    /// 型の安定 ID。エンジン reflection の型を「ポインタではなく Id」で名指す。
    /// プロパティ名・表示名・オブジェクト Id などの別種の文字列と取り違えないための型付き Id。
    /// 記述の手軽さのため string からの暗黙変換を許す。
    /// </summary>
    public readonly record struct TypeId(string Value)
    {
        public bool IsEmpty => string.IsNullOrEmpty(Value);

        public static readonly TypeId None = new(string.Empty);

        public static implicit operator TypeId(string value) => new(value);

        public override string ToString() => Value;
    }
}
