namespace ZenEditor.Material.Model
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

        /// <summary>ピン名。動的ピンのノード(Custom)がスペック変更時に in-place で書き換える(ピンの
        /// 同一性=オブジェクト参照は保つ = 接続が生き残る)。書き換え後の表示更新は VM の責務。</summary>
        public string Name { get; internal set; }

        public PinDirection Direction { get; }

        /// <summary>値型。動的ピンのノードが in-place で書き換え得る(Name と同じ規約)。</summary>
        public MaterialValueType ValueType { get; internal set; }

        /// <summary>未接続の入力ピンに使う既定スカラ値。</summary>
        public float DefaultValue { get; set; }
    }
}
