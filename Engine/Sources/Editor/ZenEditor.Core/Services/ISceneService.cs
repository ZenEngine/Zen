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

        /// <summary>アクティブシーンの型付き id。未オープンなら default(IsValid==false)。</summary>
        AssetId<WorldAsset> ActiveSceneId { get; }

        /// <summary>シーン(WorldAsset)を id で読み込んでアクティブにする。成功で true。</summary>
        Task<bool> OpenSceneAsync(AssetId<WorldAsset> scene, CancellationToken cancellationToken = default);

        /// <summary>アクティブシーンが切り替わったとき。</summary>
        event Action? ActiveSceneChanged;
    }

    public sealed class SceneService : ISceneService
    {
        private readonly IAssetManager _assets;

        public SceneService(IAssetManager assets) => _assets = assets;

        public WorldAsset? ActiveScene { get; private set; }

        public AssetId<WorldAsset> ActiveSceneId { get; private set; }

        public event Action? ActiveSceneChanged;

        public async Task<bool> OpenSceneAsync(AssetId<WorldAsset> scene, CancellationToken cancellationToken = default)
        {
            // World は重い。id 解決 + 読み込み + デシリアライズは IAssetManager の非同期 API(背景スレッド)へ。
            // await は既定で現在の文脈(UI)を捕捉して再開するので、状態更新とイベントは UI スレッドで行われる。
            AssetHandle<WorldAsset> handle = await _assets.LoadAssetAsync(scene, cancellationToken);
            if (!_assets.TryGet(handle, out WorldAsset world))
            {
                return false; // 無効ハンドル(id 未解決 / 型不一致)→ 失敗。
            }

            ActiveScene = world;
            ActiveSceneId = scene;
            ActiveSceneChanged?.Invoke();
            return true;
        }
    }
}
