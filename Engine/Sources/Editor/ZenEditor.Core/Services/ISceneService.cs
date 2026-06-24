using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// 現在開いているシーン(= <see cref="WorldAsset"/>)を管理する単一の窓口。
    /// シーンの読み込み/切替を扱い、変化を購読側(アウトライナー/ビューポート/タイトル等)へ通知する。
    /// </summary>
    public interface ISceneService
    {
        /// <summary>現在アクティブなシーン。未オープンなら null。</summary>
        WorldAsset? ActiveScene { get; }

        /// <summary>アクティブシーンの仮想パス(.znasset)。未オープンなら null。</summary>
        string? ActiveScenePath { get; }

        /// <summary>シーン(WorldAsset の .znasset)を読み込んでアクティブにする。成功で true。</summary>
        Task<bool> OpenSceneAsync(string sceneVirtualPath, CancellationToken cancellationToken = default);

        /// <summary>アクティブシーンが切り替わったとき。</summary>
        event Action? ActiveSceneChanged;
    }

    public sealed class SceneService : ISceneService
    {
        private readonly AssetManager _assets;

        public SceneService(AssetManager assets) => _assets = assets;

        public WorldAsset? ActiveScene { get; private set; }

        public string? ActiveScenePath { get; private set; }

        public event Action? ActiveSceneChanged;

        public async Task<bool> OpenSceneAsync(string sceneVirtualPath, CancellationToken cancellationToken = default)
        {
            if (!AssetPathHelper.TryGetAssetPathToFilePath(sceneVirtualPath, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return false;
            }

            // 読み込み(ファイル IO + デシリアライズ)はバックグラウンドで。型が WorldAsset でなければ失敗。
            WorldAsset? world = await Task
                .Run(() => _assets.Load(realPath) as WorldAsset, cancellationToken)
                .ConfigureAwait(true); // 呼び出し元(UI)の文脈で再開し、イベントを UI スレッドで発火させる

            if (world is null)
            {
                return false;
            }

            ActiveScene = world;
            ActiveScenePath = sceneVirtualPath;
            ActiveSceneChanged?.Invoke();
            return true;
        }
    }
}
