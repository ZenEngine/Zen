namespace ZenEditor.MaterialEditor.Model
{
    public enum PinDirection { Input, Output }

    /// <summary>
    /// ノードの入出力ピン(純モデル)。入力ピンは未接続時の既定値を持つ。
    /// 接続は <see cref="MaterialConnection"/> がグラフ側で保持する(ピンは接続を持たない)。
    /// </summary>
    public sealed class NodePin
    {
        public NodePin(MaterialNode owner, string name, PinDirection direction, MaterialValueType valueType, float defaultValue = 0f)
        {
            Owner = owner;
            Name = name;
            Direction = direction;
            ValueType = valueType;
            DefaultValue = defaultValue;
        }

        public MaterialNode Owner { get; }
        public string Name { get; }
        public PinDirection Direction { get; }
        public MaterialValueType ValueType { get; }

        /// <summary>未接続の入力ピンに使う既定スカラ値。</summary>
        public float DefaultValue { get; set; }
    }
}
