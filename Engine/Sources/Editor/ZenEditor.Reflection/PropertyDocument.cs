namespace ZenEditor.Reflection
{
    /// <summary>
    /// 1 オブジェクト分のプロパティ実体(クラス + 値ツリー)。
    /// Outliner の各要素の Payload に載せ、選択時に Details パネルへ渡す運搬役。
    /// 実エンジン連携時は、ここにランタイム側オブジェクトの ID なども持たせる。
    /// </summary>
    public sealed class PropertyDocument
    {
        public ZnClass Class { get; }
        public StructValue Value { get; }

        public PropertyDocument(ZnClass cls, StructValue value)
        {
            Class = cls;
            Value = value;
        }
    }
}
