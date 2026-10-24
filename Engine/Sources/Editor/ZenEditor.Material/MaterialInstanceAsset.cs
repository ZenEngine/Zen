using System;
using System.Collections.Generic;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Mathematics;

namespace ZenEditor.Material
{
    /// <summary>
    /// パラメータ 1 件の上書き。**キーは <see cref="ParameterId"/>(Guid)だけ**で、
    /// <see cref="ParameterName"/> は保存時点の表示名を写した非権威なコピー(差分の可読性と診断のため)。
    /// 解決には一切使わないので、親でリネームが起きても override は Guid のまま繋がり続ける
    /// (= 名前キー方式に必要だった「ロード時の名前修復パス」がそもそも要らない)。
    /// </summary>
    public sealed class MaterialScalarOverride
    {
        [ZnProperty] public Guid ParameterId { get; set; }

        /// <summary>非権威。解決に使わない(表示・差分用)。</summary>
        [ZnProperty] public string ParameterName { get; set; } = string.Empty;

        [ZnProperty] public float Value { get; set; }
    }

    /// <summary>
    /// ベクタパラメータ(Float4・カラー意味論)の上書き。キーは <see cref="ParameterId"/>(Guid)。
    /// 書き込む成分数は親側パラメータ表の componentCount が決める(スカラ表とは kind 不一致で混ざらない)。
    /// </summary>
    public sealed class MaterialVectorOverride
    {
        [ZnProperty] public Guid ParameterId { get; set; }

        /// <summary>非権威。解決に使わない(表示・差分用)。</summary>
        [ZnProperty] public string ParameterName { get; set; } = string.Empty;

        [ZnProperty] public LinearColor Value { get; set; } = LinearColor.White;
    }

    /// <summary>テクスチャパラメータの上書き。キーは <see cref="ParameterId"/>(Guid)。</summary>
    public sealed class MaterialTextureOverride
    {
        [ZnProperty] public Guid ParameterId { get; set; }

        /// <summary>非権威。解決に使わない(表示・差分用)。</summary>
        [ZnProperty] public string ParameterName { get; set; } = string.Empty;

        [ZnProperty] public HardAssetId<Texture2DAsset> Texture { get; set; }
    }

    /// <summary>
    /// マテリアルインスタンス。親マテリアルのグラフをそのまま使い、パラメータ値だけを差し替える。
    ///
    /// <para>
    /// cook 産物は**親と同じ 'MATL' product**(自己完結)。親の DXIL を同梱し <c>sourceHash</c> も親と
    /// 同一にするため、ランタイムは親子を区別せず、PSO は sourceHash キーで自動的に共有される
    /// (MaterialShaderCache)。この形なら ResMaterial にもブリッジ層にも変更が要らない。
    /// </para>
    /// <para>
    /// override のキーが Guid であることがこの設計の要。名前をキーにすると、親側のリネームのたびに
    /// 「保存済み override の名前を Guid で引き直して書き換える」修復処理が、エディタのロード時と
    /// cook 時の両方で必要になる(順序の罠つき)。Guid キーならその経路が丸ごと存在しない。
    /// </para>
    /// </summary>
    [AssetType("Zen.MaterialInstance")]
    public sealed partial class MaterialInstanceAsset : Asset
    {
        /// <summary>
        /// 親。<see cref="MaterialAsset"/> または別の <see cref="MaterialInstanceAsset"/>(ネスト可・
        /// チェーン解決は <see cref="MaterialInstanceChain"/>)。「どちらか」は静的型で表現できないため
        /// 素の <see cref="AssetId"/> で持つ(wire は AssetId&lt;T&gt; と同一の AssetRef = retype 互換)。
        /// 未設定/解決不能/循環なら cook は失敗する(既定へ縮退しない)。
        ///
        /// <para>
        /// この参照は **Include 依存**(cook が内容を消費・ランタイム閉包に入らない。AssetSystemV2 §6)。
        /// cooked product の ImportMap へはドライバの差し引きで載らない。
        /// </para>
        /// </summary>
        [ObservableProperty]
        [ZnProperty]
        public partial AssetId Parent { get; set; }

        [ObservableProperty]
        [ZnProperty]
        public partial List<MaterialScalarOverride> ScalarOverrides { get; set; } = new();

        [ObservableProperty]
        [ZnProperty]
        public partial List<MaterialVectorOverride> VectorOverrides { get; set; } = new();

        [ObservableProperty]
        [ZnProperty]
        public partial List<MaterialTextureOverride> TextureOverrides { get; set; } = new();

        /// <summary>
        /// サブサーフェスのプロファイルの上書き(Docs/Design/SubsurfaceScattering.md §8.1)。有効な参照 = 上書き、
        /// 無効(既定)= 親の指定を引き継ぐ。根が Shading Model = SubsurfaceProfile のときだけ効く(それ以外は cook が警告して落とす)。
        /// 「親の指定を外して既定のプロファイルへ戻す」は表現できない(戻したいときは既定値のプロファイル資産を指定する)。
        /// cook では Hard import = 閉包に入る。
        /// </summary>
        [ObservableProperty]
        [ZnProperty]
        public partial HardAssetId<SubsurfaceProfileAsset> SubsurfaceProfile { get; set; }
    }
}
