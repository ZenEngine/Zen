using System;
using System.Collections.Generic;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>パレット(右クリックの追加メニュー)に出す 1 項目。</summary>
    public sealed class NodeCatalogEntry
    {
        public NodeCatalogEntry(string displayName, Func<MaterialNode> create)
        {
            DisplayName = displayName;
            Create = () => Identify(create());
        }

        public string DisplayName { get; }
        public Func<MaterialNode> Create { get; }

        /// <summary>
        /// パレットから作られたパラメータノードへ新しい Guid を発行する。ここで採番しておかないと
        /// 未採番のまま残り、グラフ境界で表示名からの決定的シード(移行用の経路)に落ちてしまう —
        /// その場合、既定名のまま 2 個追加すると同じ Guid になり 1 パラメータへ潰れる。
        /// </summary>
        private static MaterialNode Identify(MaterialNode node)
        {
            if (node is IParameterNode parameter)
            {
                parameter.ParameterId = Guid.NewGuid();
            }
            return node;
        }
    }

    /// <summary>追加可能なノード型の一覧。新ノードを足すときはここに 1 行追加するだけ。</summary>
    public static class NodeCatalog
    {
        public static IReadOnlyList<NodeCatalogEntry> Entries { get; } = new[]
        {
            new NodeCatalogEntry("Constant", () => new ConstantNode()),
            new NodeCatalogEntry("Vector2", () => new Vector2Node()),
            new NodeCatalogEntry("Vector3", () => new Vector3Node()),
            new NodeCatalogEntry("Vector4", () => new Vector4Node()),
            new NodeCatalogEntry("Scalar Parameter", () => new ScalarParameterNode()),
            new NodeCatalogEntry("Vector Parameter", () => new VectorParameterNode()),
            new NodeCatalogEntry("Collection Parameter", () => new CollectionParameterNode()),
            new NodeCatalogEntry("Texture Coordinate", () => new TextureCoordinateNode()),
            new NodeCatalogEntry("Vertex Color", () => new VertexColorNode()),
            new NodeCatalogEntry("Time", () => new TimeNode()),
            new NodeCatalogEntry("World Position", () => new WorldPositionNode()),
            new NodeCatalogEntry("View Direction", () => new ViewDirectionNode()),
            new NodeCatalogEntry("Vertex Normal", () => new VertexNormalNode()),
            new NodeCatalogEntry("Object Position", () => new ObjectPositionNode()),
            new NodeCatalogEntry("Transform Position", () => new TransformPositionNode()),
            new NodeCatalogEntry("Transform Vector", () => new TransformVectorNode()),
            new NodeCatalogEntry("Object Bounds", () => new ObjectBoundsNode()),
            new NodeCatalogEntry("Per-Instance Random", () => new PerInstanceRandomNode()),
            new NodeCatalogEntry("Exposure", () => new ExposureNode()),
            new NodeCatalogEntry("Water Info", () => new WaterInfoNode()),
            new NodeCatalogEntry("Particle Color", () => new ParticleColorNode()),
            new NodeCatalogEntry("Texture Sample", () => new TextureSampleNode()),
            new NodeCatalogEntry("TextureCube Sample", () => new TextureCubeSampleNode()),
            new NodeCatalogEntry("Add", () => new AddNode()),
            new NodeCatalogEntry("Subtract", () => new SubtractNode()),
            new NodeCatalogEntry("Multiply", () => new MultiplyNode()),
            new NodeCatalogEntry("Divide", () => new DivideNode()),
            new NodeCatalogEntry("One Minus", () => new OneMinusNode()),
            new NodeCatalogEntry("Power", () => new PowerNode()),
            new NodeCatalogEntry("Min", () => new MinNode()),
            new NodeCatalogEntry("Max", () => new MaxNode()),
            new NodeCatalogEntry("Clamp", () => new ClampNode()),
            new NodeCatalogEntry("Saturate", () => new SaturateNode()),
            new NodeCatalogEntry("Lerp", () => new LerpNode()),
            new NodeCatalogEntry("Smoothstep", () => new SmoothstepNode()),
            new NodeCatalogEntry("If", () => new IfNode()),
            new NodeCatalogEntry("Static Switch", () => new StaticSwitchNode()),
            new NodeCatalogEntry("Custom", () => new CustomNode()),
            new NodeCatalogEntry("Dot", () => new DotNode()),
            new NodeCatalogEntry("Normalize", () => new NormalizeNode()),
            new NodeCatalogEntry("Abs", () => new AbsNode()),
            new NodeCatalogEntry("Frac", () => new FracNode()),
            new NodeCatalogEntry("Floor", () => new FloorNode()),
            new NodeCatalogEntry("Ceil", () => new CeilNode()),
            new NodeCatalogEntry("Fmod", () => new FmodNode()),
            new NodeCatalogEntry("Step", () => new StepNode()),
            new NodeCatalogEntry("Component Mask", () => new ComponentMaskNode()),
            new NodeCatalogEntry("Append", () => new AppendNode()),
            new NodeCatalogEntry("Sin", () => new SinNode()),
            new NodeCatalogEntry("Cos", () => new CosNode()),
            new NodeCatalogEntry("Reroute", () => new RerouteNode()),
            new NodeCatalogEntry("Comment", () => new CommentNode()),
        };
    }
}
