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

        /// <summary>現在開いているレベルの編集セッション(authoritative モデル + 索引 + 編集入口)。未オープンなら null。</summary>
        WorldDocument? ActiveDocument { get; }

        /// <summary>アクティブシーンの型付き id。未オープンなら default(IsValid==false)。</summary>
        AssetId<WorldAsset> ActiveSceneId { get; }

        /// <summary>シーン(WorldAsset)を id で読み込んでアクティブにする。成功で true。</summary>
        Task<bool> OpenSceneAsync(AssetId<WorldAsset> scene, CancellationToken cancellationToken = default);

        /// <summary>アクティブシーンが切り替わったとき。</summary>
        event Action? ActiveSceneChanged;

        /// <summary>シーン内容(エンティティの追加/削除/改名など)が変わったとき(粗い通知)。</summary>
        event Action? SceneContentChanged;

        /// <summary>編集が適用されたとき、その差分(購読側=Outliner 等が該当ノードだけ更新するため)。</summary>
        event Action<SceneChangeBatch>? Edited;

        /// <summary>空のシーンを新規作成してアクティブにする(in-memory。アセット未保存)。</summary>
        void NewEmptyScene(string name);

        /// <summary>アクティブシーンの内容が変わったことを通知する(エンティティ追加など編集操作の後に呼ぶ)。</summary>
        void NotifyContentChanged();
    }

    internal sealed class SceneService : ISceneService
    {
        private readonly IAssetManager _assets;
        private readonly IUndoService _undo;
        private readonly IAssetSessionRegistry _sessions; // 開いているセッションを id で引けるよう登録
        private WorldDocument? _document;

        public SceneService(IAssetManager assets, IUndoService undo, IAssetSessionRegistry sessions)
        {
            _assets = assets;
            _undo = undo;
            _sessions = sessions;
        }

        public WorldAsset? ActiveScene => _document?.Asset;

        public WorldDocument? ActiveDocument => _document;

        public AssetId<WorldAsset> ActiveSceneId { get; private set; }

        public event Action? ActiveSceneChanged;

        public event Action? SceneContentChanged;

        public event Action<SceneChangeBatch>? Edited;

        public void NewEmptyScene(string name)
        {
            SetDocument(new WorldDocument(new WorldAsset { Name = name }, _undo), default);
        }

        public void NotifyContentChanged() => SceneContentChanged?.Invoke();

        public async Task<bool> OpenSceneAsync(AssetId<WorldAsset> scene, CancellationToken cancellationToken = default)
        {
            // World は重い。id 解決 + 読み込み + デシリアライズは IAssetManager の非同期 API(背景スレッド)へ。
            // await は既定で現在の文脈(UI)を捕捉して再開するので、状態更新とイベントは UI スレッドで行われる。
            AssetHandle<WorldAsset> handle = await _assets.LoadAssetAsync(scene, cancellationToken);
            if (!_assets.TryGet(handle, out WorldAsset world))
            {
                return false; // 無効ハンドル(id 未解決 / 型不一致)→ 失敗。
            }

            // world は LoadAssetAsync→Register で自身の id を持つ。WorldDocument へ id を渡す必要はない。
            SetDocument(new WorldDocument(world, _undo), scene);
            return true;
        }

        // 開いている document を差し替え、編集の Changed を SceneContentChanged へ橋渡しする(Outliner 再取得の起点)。
        private void SetDocument(WorldDocument document, AssetId<WorldAsset> sceneId)
        {
            if (_document != null)
            {
                _document.Changed -= OnDocumentChanged;
                _document.DirtyChanged -= OnDocumentDirtyChanged;
                _sessions.Unregister(_document.AssetId);
            }
            _document = document;
            _document.Changed += OnDocumentChanged;
            _document.DirtyChanged += OnDocumentDirtyChanged;
            // このレベルのセッションを id で引けるよう登録する。これで型に依らない「id で保存」
            // (コンテンツブラウザ等 → IAssetManager.SaveAsync)がシーンにも効く。
            _sessions.Register(_document.Session);
            ActiveSceneId = sceneId;
            ActiveSceneChanged?.Invoke();
        }

        private void OnDocumentChanged(SceneChangeBatch batch)
        {
            Edited?.Invoke(batch);       // 差分(Outliner の incremental 更新)
            SceneContentChanged?.Invoke(); // 粗い通知(タイトル/ビューポート等)
        }

        // dirty の真実は WorldDocument。AssetManager の id 索引へミラーする(コンテンツブラウザの未保存マーク用)。
        private void OnDocumentDirtyChanged(bool dirty)
        {
            if (_document is null)
            {
                return;
            }
            if (dirty)
            {
                _assets.MarkDirty(_document.AssetId);
            }
            else
            {
                _assets.ClearDirty(_document.AssetId);
            }
        }
    }
}
