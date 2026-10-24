using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.WorldPartition.Model;

namespace ZenEditor.WorldPartition.Scene
{
    /// <summary>地図のツールバーで選べるバイオーム(ヒートマップのレイヤー選択と焼きの対象)。</summary>
    public sealed record MapVegetationSetChoice(AssetId SetId, string Path, IReadOnlyList<string> LayerNames)
    {
        public string DisplayName => System.IO.Path.GetFileNameWithoutExtension(Path);
    }

    /// <summary>焼きの結果(地図のステータスと、焼き直したバジェット地図)。</summary>
    public sealed record PlacementMapBakeResult(bool Success, string Message, MapSectorOverlay? Budget);

    /// <summary>
    /// 手続き配置の地図オーバーレイと焼きの口(ProceduralLandscape.md §8)。World Partition は配置の実装(native 焼きホスト)を知らず、
    /// これだけを使う(実装 = ZenEditor.PlacementEditor)。未登録なら地図は配置ツールバーを出さない。
    /// </summary>
    public interface IPlacementMapSource
    {
        /// <summary>プロジェクトの Biome アセット(パス順)。</summary>
        IReadOnlyList<MapVegetationSetChoice> ListVegetationSets();

        /// <summary>
        /// レベルの地形上で、バイオームのレイヤーの viability を評価した画像(§8 ヒートマップ)。レベル/地形は保存済みのものを読み、
        /// バイオームは編集中の内容を使う。失敗は例外(理由付き)。
        /// </summary>
        Task<MapImageOverlay> BuildHeatmapAsync(AssetId levelId, AssetId biomeId, int layerIndex, CancellationToken cancellation);

        /// <summary>レベルの焼き product のバジェット地図(product が無ければ null)。</summary>
        Task<MapSectorOverlay?> LoadBudgetAsync(AssetId levelId, CancellationToken cancellation);

        /// <summary>
        /// 焼く(保存済みのレベル/バイオーム/地形を読む)。worldRegion = ワールド矩形(m)を覆うセクタだけの領域焼き(null = 全体の差分再焼き)。
        /// force = 入力が変わっていなくても領域内(領域なしなら全体)を焼き直す。
        /// allowUnsavedLevel = レベルが未保存でも焼く(レベルから読むのは台帳だけ = 保存済みの台帳を使う)。地形の保存で確定する自動焼きが使う
        /// (Entity を触っただけで地形の確定が止まらないように)。地図の Bake は既定どおり未保存を断る。
        /// </summary>
        Task<PlacementMapBakeResult> BakeAsync(AssetId levelId, IReadOnlyList<AssetId> biomeIds, (double X0, double Z0, double X1, double Z1)? worldRegion,
            bool force, CancellationToken cancellation, bool allowUnsavedLevel = false);
    }
}
