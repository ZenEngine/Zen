using System;
using System.Collections.Generic;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Material
{
    /// <summary>
    /// マテリアルグラフの保存形。node は <see cref="MaterialNode"/> をそのまま**型付き多相**で持つ
    /// (ZTFS v2: 宣言型 abstract → 実行時型の [ZnClass] schema name が "$type" として wire に載る)。
    /// プロパティバッグ(名前/文字列値の平坦化)は存在しない — 参照(AssetId&lt;T&gt;)も型のまま
    /// wire に載るため、Dependency Visitor が source ヘッダの ImportMap を機械生成できる。
    ///
    /// 所有権: 文書とライブグラフは**ノードを共有しない**。FromGraph/ToGraph の両方向で
    /// ZTFS 往復クローンを取り、編集中のグラフ操作が保存済み文書へ(またはその逆へ)漏れない。
    /// </summary>
    public sealed class MaterialGraphDocument
    {
        [ZnProperty] public List<MaterialNode> Nodes { get; set; } = new();
        [ZnProperty] public List<MaterialConnectionRecord> Connections { get; set; } = new();

        public static MaterialGraphDocument FromGraph(MaterialGraph graph)
        {
            var document = new MaterialGraphDocument();
            var nodeToIndex = new Dictionary<MaterialNode, int>();

            foreach (MaterialNode node in graph.Nodes)
            {
                nodeToIndex[node] = document.Nodes.Count;
                document.Nodes.Add(node);
            }

            foreach (MaterialConnection connection in graph.Connections)
            {
                if (!nodeToIndex.TryGetValue(connection.From.Owner, out int fromNode)
                    || !nodeToIndex.TryGetValue(connection.To.Owner, out int toNode))
                {
                    continue;
                }

                int fromPin = PinIndex(connection.From.Owner.Outputs, connection.From);
                int toPin = PinIndex(connection.To.Owner.Inputs, connection.To);
                if (fromPin < 0 || toPin < 0)
                {
                    continue; // ピン集合から外れた孤児接続(動的ピンの縮小)は保存しない
                }
                document.Connections.Add(new MaterialConnectionRecord
                {
                    FromNode = fromNode,
                    FromPin = fromPin,
                    ToNode = toNode,
                    ToPin = toPin,
                });
            }

            MaterialGraphDocument saved = Clone(document); // ライブノードを共有しない(文書は独立所有)
            // 保存側でも採番しておく = wire には必ず Guid が載る(未採番のまま永続化しない)。
            MaterialParameterIds.Normalize(saved.Nodes);
            return saved;
        }

        public MaterialGraph ToGraph()
        {
            MaterialGraphDocument document = Clone(this); // 文書のノードを共有しない(グラフは独立所有)
            // Guid 導入前のアセットはここで採番される(種別+表示名からの決定的シード)。
            // 決定的なので再保存を強制しなくてよい — 何度ロードしても同じ Guid へ収束する。
            MaterialParameterIds.Normalize(document.Nodes);
            var graph = new MaterialGraph();
            var indexToNode = new Dictionary<int, MaterialNode>();

            for (int i = 0; i < document.Nodes.Count; i++)
            {
                MaterialNode node = document.Nodes[i];
                if (node is MaterialOutputNode restored)
                {
                    // Output は MaterialGraph ctor が常に所有する。復元インスタンスは採用せず状態だけ写す。
                    graph.Output.EditorX = restored.EditorX;
                    graph.Output.EditorY = restored.EditorY;
                    graph.Output.InputDefaults = restored.InputDefaults;
                    graph.Output.BlendMode = restored.BlendMode;
                    graph.Output.ShadingModel = restored.ShadingModel;
                    graph.Output.OpacityMaskClipValue = restored.OpacityMaskClipValue;
                    graph.Output.TwoSided = restored.TwoSided; // 写し漏れると保存で両面が消える(product flags bit0)
                    graph.Output.SpecularAntiAliasing = restored.SpecularAntiAliasing; // 写し漏れると保存で幾何スペキュラ AA が消える
                    graph.Output.CompositeAfterDepthOfField = restored.CompositeAfterDepthOfField; // 写し漏れると保存で DOF 後合成が消える(product flags bit3)
                    graph.Output.SubsurfaceProfile = restored.SubsurfaceProfile; // 写し漏れると保存でプロファイルの指定が消える
                    indexToNode[i] = graph.Output;
                    continue;
                }
                graph.Add(node);
                indexToNode[i] = node;
            }

            foreach (MaterialConnectionRecord connection in document.Connections)
            {
                if (!indexToNode.TryGetValue(connection.FromNode, out MaterialNode? fromNode)
                    || !indexToNode.TryGetValue(connection.ToNode, out MaterialNode? toNode)
                    || connection.FromPin < 0
                    || connection.FromPin >= fromNode.Outputs.Count
                    || connection.ToPin < 0
                    || connection.ToPin >= toNode.Inputs.Count)
                {
                    continue;
                }

                graph.Connect(fromNode.Outputs[connection.FromPin], toNode.Inputs[connection.ToPin]);
            }

            return graph;
        }

        /// <summary>ZTFS 往復によるディープクローン(wire に載る面=保存されるものだけが複製される)。</summary>
        private static MaterialGraphDocument Clone(MaterialGraphDocument document)
        {
            var serializer = new FieldTaggedSerializer();
            return serializer.Deserialize<MaterialGraphDocument>(serializer.Serialize(document));
        }

        private static int PinIndex(IReadOnlyList<NodePin> pins, NodePin pin)
        {
            for (int i = 0; i < pins.Count; i++)
            {
                if (ReferenceEquals(pins[i], pin))
                {
                    return i;
                }
            }

            return -1;
        }
    }

    /// <summary>接続(node index + pin index)。index は <see cref="MaterialGraphDocument.Nodes"/> 順。</summary>
    public sealed class MaterialConnectionRecord
    {
        [ZnProperty] public int FromNode { get; set; }
        [ZnProperty] public int FromPin { get; set; }
        [ZnProperty] public int ToNode { get; set; }
        [ZnProperty] public int ToPin { get; set; }
    }
}
