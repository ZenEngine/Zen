using System;
using System.ComponentModel;
using ZenEditor.Core.Serialization;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Material.Compiler;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>テクスチャ座標の組(UV0 / UV1)。数値は生成 Slang の <c>ctx.uv0</c> / <c>ctx.uv1</c> に対応する。</summary>
    public enum TextureCoordinateIndex
    {
        UV0 = 0,
        UV1 = 1,
    }

    /// <summary>
    /// テクスチャ座標。出力のみ(Float2)。<see cref="CoordinateIndex"/> = UV0 は <c>ctx.uv0</c>、UV1 は <c>ctx.uv1</c>
    /// (第 2 UV を持たないメッシュでは UV0 と同じ値。Docs/Design/VertexColorUv1.md)。
    /// </summary>
    [ZnClass]
    public sealed partial class TextureCoordinateNode : MaterialNode
    {
        public TextureCoordinateNode() => AddOutput("UV", MaterialValueType.Float2);

        public override string Title => CoordinateIndex == TextureCoordinateIndex.UV0 ? "Texture Coordinate" : "Texture Coordinate (UV1)";

        /// <summary>読む UV の組(既定 UV0 = 従来どおり)。</summary>
        [ObservableProperty]
        [DisplayName("Coordinate Index")]
        [Category("Texture Coordinate")]
        [ZnProperty]
        public partial TextureCoordinateIndex CoordinateIndex { get; set; }

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new TexCoordExpr { Index = (int)CoordinateIndex, Source = this };
    }

    /// <summary>
    /// 頂点カラー(COLOR_0。リニア)。出力のみ。<c>ctx.color0</c> を読む。頂点カラーを持たないメッシュ・経路(粒子・水)では
    /// 白(1,1,1,1)。glTF の取り込みは Base Color と Alpha にこれを掛ける(Docs/Design/VertexColorUv1.md §3.4)。
    /// 頂点段(Position Offset)では使えない(頂点段のコンテキストに頂点カラーが無い)。
    /// </summary>
    [ZnClass]
    public sealed class VertexColorNode : MaterialNode
    {
        private readonly NodePin _rgb;
        private readonly NodePin _rgba;
        private readonly NodePin _r;
        private readonly NodePin _g;
        private readonly NodePin _b;
        private readonly NodePin _a;

        public VertexColorNode()
        {
            // 出力順は保存済みグラフのピン index 互換のため末尾追加のみ。
            _rgb = AddOutput("RGB", MaterialValueType.Float3);
            _a = AddOutput("A", MaterialValueType.Float1);
            _rgba = AddOutput("RGBA", MaterialValueType.Float4);
            _r = AddOutput("R", MaterialValueType.Float1);
            _g = AddOutput("G", MaterialValueType.Float1);
            _b = AddOutput("B", MaterialValueType.Float1);
        }

        public override string Title => "Vertex Color";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new VertexColorExpr("rgb", MaterialValueType.Float3) { Source = this };

        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr)
        {
            if (outputPin == _rgba) { return new VertexColorExpr("", MaterialValueType.Float4) { Source = this }; }
            if (outputPin == _a) { return new VertexColorExpr("a", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _r) { return new VertexColorExpr("r", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _g) { return new VertexColorExpr("g", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _b) { return new VertexColorExpr("b", MaterialValueType.Float1) { Source = this }; }
            return baseExpr; // RGB
        }
    }

    /// <summary>
    /// 経過時間 秒(Float1)。出力のみ。<c>ctx.time</c> をそのまま出す。値の出所は描画経路
    /// (ラスタ/シャドウ = push 定数、VisBuffer = パス定数)が SurfaceContext へ充填する。
    /// </summary>
    [ZnClass]
    public sealed class TimeNode : MaterialNode
    {
        public TimeNode() => AddOutput("Time", MaterialValueType.Float1);

        public override string Title => "Time";

        public override MaterialExpr Lower(IMaterialLowering lowering) =>
            new TimeExpr { Source = this };
    }

    /// <summary>
    /// per-sample のサンプラアドレスモード override。<see cref="Inherit"/> は「テクスチャアセット既定
    /// (Texture2DAsset.AddressMode)に従う」。数値は cooked product
    /// (C++ MaterialProductTexture::addressOverride。0=Inherit/1=Wrap/2=Clamp/3=Mirror)の wire 値と
    /// 一致させる。解決はランタイムの bind 時(cook はテクスチャ asset を開かない = Reference 依存のまま)。
    /// </summary>
    public enum TextureSamplerOverride
    {
        Inherit = 0,
        Wrap = 1,
        Clamp = 2,
        Mirror = 3,
    }

    /// <summary>
    /// per-sample のフィルタ override(C++ MaterialProductTexture::filterOverride の wire 値と一致)。
    /// <see cref="Inherit"/> = Linear + プロジェクトの異方性設定。<see cref="Nearest"/> = Point(mip も最近傍。glTF の NEAREST_MIPMAP_NEAREST)。
    /// <see cref="NearestNoMips"/> = Point かつ mip 0 だけを読む(glTF の min = NEAREST = mip を使わない)。
    /// </summary>
    public enum TextureFilterOverride
    {
        Inherit = 0,
        Linear = 1,
        Nearest = 2,
        NearestNoMips = 3,
    }

    /// <summary>
    /// テクスチャ欄の役割。未指定・読み込み中・未解決のあいだランタイムが代わりに結線する既定テクスチャを決める
    /// (Color = 灰・欠落はマゼンタ / Linear = 灰 / Normal = 平らな法線)。<see cref="Auto"/> はコンパイラが
    /// グラフから決める(Output.Normal へ届くサンプルは Normal、それ以外は Color)。
    /// product へは解決済みの <see cref="Compiler.MaterialTextureKind"/> が落ちる。
    /// </summary>
    public enum TextureSamplerKind
    {
        Auto = 0,
        Color = 1,
        Linear = 2,
        Normal = 3,
    }

    /// <summary>
    /// bindless テクスチャサンプル。参照(<see cref="Texture"/>)は <c>GeneratedMaterialParams</c> の
    /// <c>uint</c>(bindless SRV index)フィールドへ落ち、値はシェーダに焼かない(ランタイムが解決)。
    /// UV 未接続なら <see cref="TextureCoordinateNode"/> 相当(<c>ctx.uv0</c>)を既定に使う。
    /// 出力は基底 Float4 サンプルを共有し、RGB/R/G/B/A はスウィズルで取り出す。
    /// </summary>
    [ZnClass]
    public sealed partial class TextureSampleNode : MaterialNode, IParameterNode
    {
        private readonly NodePin _uv;
        private readonly NodePin _rgba;
        private readonly NodePin _rgb;
        private readonly NodePin _r;
        private readonly NodePin _g;
        private readonly NodePin _b;
        private readonly NodePin _a;

        public TextureSampleNode()
        {
            _uv = AddInput("UV", MaterialValueType.Float2);
            _rgba = AddOutput("RGBA", MaterialValueType.Float4);
            _rgb = AddOutput("RGB", MaterialValueType.Float3);
            _r = AddOutput("R", MaterialValueType.Float1);
            _g = AddOutput("G", MaterialValueType.Float1);
            _b = AddOutput("B", MaterialValueType.Float1);
            _a = AddOutput("A", MaterialValueType.Float1);
        }

        public override string Title => "Texture Sample";

        /// <summary>参照テクスチャ。データ側で bindless index へ解決される(変更で VM のサムネ更新を通知)。</summary>
        [ObservableProperty]
        [DisplayName("Texture")]
        [Category("Texture")]
        [ZnProperty]
        public partial HardAssetId<Texture2DAsset> Texture { get; set; }

        /// <summary>
        /// per-sample のサンプラ override。値はデータ(product のテクスチャ表)だけを流れ、
        /// 生成 Slang には現れない = 変更しても SourceHash/PSO は不変。
        /// 同一 Guid のサンプルは 1 バインディングへ集約されるため、override は**最初のノード勝ち**。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Sampler Override")]
        [Category("Texture")]
        [ZnProperty]
        public partial TextureSamplerOverride SamplerOverride { get; set; } // 既定 = Inherit(enum 0)

        /// <summary>
        /// V 軸だけのアドレスモード override。<see cref="TextureSamplerOverride.Inherit"/> = U と同じ(<see cref="SamplerOverride"/>
        /// の実効値)。U/V で違うラップ(glTF の wrapS ≠ wrapT)を表す。集約は最初のノード勝ち(SamplerOverride と同じ)。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Sampler Override V")]
        [Category("Texture")]
        [ZnProperty]
        public partial TextureSamplerOverride SamplerOverrideV { get; set; } // 既定 = Inherit(= U と同じ)

        /// <summary>フィルタ override(Inherit = Linear + 異方性)。データだけを流れる = SourceHash/PSO 不変。最初のノード勝ち。</summary>
        [ObservableProperty]
        [DisplayName("Sampler Filter")]
        [Category("Texture")]
        [ZnProperty]
        public partial TextureFilterOverride SamplerFilter { get; set; }

        /// <summary>
        /// テクスチャ欄の役割(読み込み中・欠落のときの既定テクスチャを決める)。既定 = Auto(Output.Normal へ届けば
        /// Normal、それ以外は Color)。値はデータ(product のテクスチャ表)だけを流れ、生成 Slang には現れない。
        /// 同一 Guid のサンプルは 1 バインディングへ集約されるため、**最初のノード勝ち**(override と同じ)。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Sampler Kind")]
        [Category("Texture")]
        [ZnProperty]
        public partial TextureSamplerKind SamplerKind { get; set; } // 既定 = Auto(enum 0)

        /// <summary>
        /// パラメータの永続的な同一性。既定は未採番(<see cref="Guid.Empty"/>)で、
        /// <see cref="MaterialParameterIds.Normalize"/> がグラフ境界で採番する。
        /// </summary>
        [Browsable(false)]
        [ZnProperty]
        public Guid ParameterId { get; set; }

        string IParameterNode.ParameterKind => "texture";

        /// <summary>表示名。生成シェーダには現れない。同一 Guid は 1 バインディングへ集約される。</summary>
        [DisplayName("Name")]
        [Category("Texture")]
        [ZnProperty]
        public string ParameterName { get; set; } = "Texture";

        public override MaterialExpr Lower(IMaterialLowering lowering)
        {
            MaterialExpr uv = lowering.LowerConnectedInput(_uv) ?? new TexCoordExpr { Index = 0, Source = this };
            return new TextureSampleExpr(ParameterId, ParameterName, Texture.Value, uv, SamplerOverride, SamplerKind,
                SamplerOverrideV, SamplerFilter) { Source = this };
        }

        // 基底(Float4 サンプル)から各出力ピンをスウィズルで取り出す。RGBA はそのまま共有。
        public override MaterialExpr LowerOutput(NodePin outputPin, MaterialExpr baseExpr)
        {
            if (outputPin == _rgba) { return baseExpr; }
            if (outputPin == _rgb) { return new SwizzleExpr(baseExpr, "rgb", MaterialValueType.Float3) { Source = this }; }
            if (outputPin == _r) { return new SwizzleExpr(baseExpr, "r", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _g) { return new SwizzleExpr(baseExpr, "g", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _b) { return new SwizzleExpr(baseExpr, "b", MaterialValueType.Float1) { Source = this }; }
            if (outputPin == _a) { return new SwizzleExpr(baseExpr, "a", MaterialValueType.Float1) { Source = this }; }
            return baseExpr;
        }
    }
}
