using Avalonia.Media;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>ノードの見た目上の種別(ヘッダ色の単位)。モデル型から決定的に導く。</summary>
    public enum NodeCategory
    {
        /// <summary>最終出力(Material Output)。</summary>
        Output,
        /// <summary>値がソースへ焼かれる定数(Constant / Vector2〜4)。</summary>
        Constant,
        /// <summary>データ側に置かれ、インスタンスから上書きできるパラメータ(Scalar/Vector Parameter)。</summary>
        Parameter,
        /// <summary>テクスチャ参照とサンプル(Texture Sample)。</summary>
        Texture,
        /// <summary>描画コンテキストから読む入力(Texture Coordinate / Time)。</summary>
        Input,
        /// <summary>算術・関数・条件(IMathNode / If)。</summary>
        Math,
        /// <summary>配線補助(Reroute / Comment)やその他。</summary>
        Utility,
    }

    /// <summary>種別 → ヘッダ色の対応。ノードを足すときは <see cref="Of"/> に振り分けを 1 行足すだけ。</summary>
    public static class NodeCategoryColors
    {
        public static NodeCategory Of(MaterialNode node) => node switch
        {
            MaterialOutputNode => NodeCategory.Output,
            ConstantNode or Vector2Node or Vector3Node or Vector4Node => NodeCategory.Constant,
            TextureSampleNode or TextureCubeSampleNode => NodeCategory.Texture, // IParameterNode でもあるが見た目はテクスチャ優先
            IParameterNode => NodeCategory.Parameter,
            TextureCoordinateNode or TimeNode => NodeCategory.Input,
            IMathNode or IfNode or StaticSwitchNode or CustomNode => NodeCategory.Math,
            _ => NodeCategory.Utility,
        };

        // 選択枠(#F0A020 橙)や背景(#2B2F33)と衝突しない、彩度控えめの暗色。ヘッダ文字は明色前提。
        private static readonly IBrush Output = Brush("#FF7A2A2A");    // 赤
        private static readonly IBrush Constant = Brush("#FF2E6E3A");  // 緑
        private static readonly IBrush Parameter = Brush("#FF2A7A6A"); // 青緑
        private static readonly IBrush Texture = Brush("#FF6A3A8A");   // 紫
        private static readonly IBrush Input = Brush("#FF8A6A2A");     // 琥珀
        private static readonly IBrush Math = Brush("#FF3A5A8A");      // 青
        private static readonly IBrush Utility = Brush("#FF3A4148");   // テーマ既定(Node.HeaderColor)

        public static IBrush HeaderBrush(NodeCategory category) => category switch
        {
            NodeCategory.Output => Output,
            NodeCategory.Constant => Constant,
            NodeCategory.Parameter => Parameter,
            NodeCategory.Texture => Texture,
            NodeCategory.Input => Input,
            NodeCategory.Math => Math,
            _ => Utility,
        };

        public static IBrush HeaderBrush(MaterialNode node) => HeaderBrush(Of(node));

        private static IBrush Brush(string hex)
        {
            return new SolidColorBrush(Color.Parse(hex)).ToImmutable();
        }
    }
}
