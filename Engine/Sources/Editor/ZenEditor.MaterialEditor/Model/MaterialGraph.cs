using System.Collections.Generic;
using System.Linq;
using ZenEditor.MaterialEditor.Model.Nodes;

namespace ZenEditor.MaterialEditor.Model
{
    /// <summary>
    /// マテリアルグラフ(マテリアルアセットの中身・純モデル)。ノードと接続を保持し、
    /// 出力ノード(<see cref="Output"/>)を起点にコンパイルされる。
    /// </summary>
    public sealed class MaterialGraph
    {
        private readonly List<MaterialNode> _nodes = new();
        private readonly List<MaterialConnection> _connections = new();

        public MaterialGraph()
        {
            Output = new MaterialOutputNode { EditorX = 520, EditorY = 160 };
            _nodes.Add(Output);
        }

        public IReadOnlyList<MaterialNode> Nodes => _nodes;
        public IReadOnlyList<MaterialConnection> Connections => _connections;

        /// <summary>最終出力ノード(ルート・削除不可)。</summary>
        public MaterialOutputNode Output { get; }

        public void Add(MaterialNode node) => _nodes.Add(node);

        public void Remove(MaterialNode node)
        {
            if (node == Output)
            {
                return; // ルートは消さない
            }
            _connections.RemoveAll(c => c.From.Owner == node || c.To.Owner == node);
            _nodes.Remove(node);
        }

        /// <summary>出力ピン → 入力ピンを接続する。入力は単一接続なので既存を置き換える。</summary>
        public MaterialConnection Connect(NodePin from, NodePin to)
        {
            _connections.RemoveAll(c => c.To == to);
            var connection = new MaterialConnection(from, to);
            _connections.Add(connection);
            return connection;
        }

        public void Disconnect(MaterialConnection connection) => _connections.Remove(connection);

        /// <summary>入力ピンに繋がっている接続(無ければ null)。</summary>
        public MaterialConnection? ConnectionTo(NodePin inputPin) =>
            _connections.FirstOrDefault(c => c.To == inputPin);
    }
}
