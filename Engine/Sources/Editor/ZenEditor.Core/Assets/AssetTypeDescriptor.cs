namespace ZenEditor.Core.Assets
{
    public sealed class AssetTypeDescriptor
    {
        public required Type Type { get; init; }

        public required string DisplayName { get; init; }

        public string? Icon { get; init; }

        public IAssetFactory? Factory { get; init; }

        public IAssetCooker? Cooker { get; init; }

        /// <summary>
        /// ランタイムがソース .znasset(エディタ payload)を直接読めず、<see cref="Cooker"/> の出力を読む型か。
        /// true の型は SceneSync の RegisterAssetPath で **cook 出力のパス**を登録する(cook-on-resolve)。
        /// false(既定)はソースのまま登録する(メッシュ等、source=runtime 兼用の型)。
        /// </summary>
        public bool RuntimeUsesCookedOutput { get; init; }

        public Func<Asset, ObjectThumbnail?>? Thumbnail { get; init; }

        /// <summary>
        /// コンテンツブラウザのタイル下部に出す型識別カラー("#RRGGBB")。null の型は中立グレーになる。
        /// 型の見分け(Prefab / Static Mesh 等)を一目で付けるための表示専用メタデータ。
        /// </summary>
        public string? AccentColor { get; init; }

        /// <summary>
        /// プロジェクト内に置けるこの型の資産の数の上限(0 = 上限なし)。ランタイムが固定の枠で持つ型
        /// (例: サブサーフェスのプロファイル = シーンごとに 255 枠)が、実行時に初めて分かる枠切れを作らないために宣言する。
        /// 同時にロードされる集合は必ずプロジェクトの部分集合なので、プロジェクト全体で数を抑えれば、どの閉包を重ねて
        /// ロードしても枠は足りる。検査は <see cref="AssetProjectLimits.Validate"/>(cook の入口が呼ぶ)。
        /// </summary>
        public int MaxAssetsPerProject { get; init; }
    }
}
