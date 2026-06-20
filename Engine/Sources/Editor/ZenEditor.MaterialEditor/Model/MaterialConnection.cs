namespace ZenEditor.MaterialEditor.Model
{
    /// <summary>出力ピン(<see cref="From"/>)→ 入力ピン(<see cref="To"/>)の接続(純モデル)。</summary>
    public sealed class MaterialConnection
    {
        public MaterialConnection(NodePin from, NodePin to)
        {
            From = from;
            To = to;
        }

        /// <summary>接続元(出力ピン)。</summary>
        public NodePin From { get; }

        /// <summary>接続先(入力ピン)。</summary>
        public NodePin To { get; }
    }
}
