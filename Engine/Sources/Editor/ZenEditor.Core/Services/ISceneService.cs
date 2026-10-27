using ZenEditor.UndoRedo;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// 現在開いているシーン(= <see cref="LevelAsset"/>)を管理する単一の窓口。
    /// シーンの読み込み/切替を扱い、変化を購読側(アウトライナー/ビューポート/タイトル等)へ通知する。
    /// </summary>
    public interface ISceneService
    {
        /// <summary>現在アクティブなシーン。未オープンなら null。</summary>
        LevelAsset? ActiveScene { get; }

        /// <summary>現在開いているレベルの編集セッション(authoritative モデル + 索引 + 編集入口)。未オープンなら null。</summary>
        EntityDocument? ActiveDocument { get; }

        /// <summary>アクティブシーンの型付き id。未オープンなら default(IsValid==false)。</summary>
        AssetId ActiveSceneId { get; }

        /// <summary>シーン(LevelAsset)を id で読み込んでアクティブにする。成功で true。= <see cref="PrepareSceneAsync"/> → <see cref="ActivateScene"/>。</summary>
        Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default);

        /// <summary>
        /// シーンを読み込んで文書を組む(まだアクティブにしない)。id 未解決 / 型不一致なら null。
        /// 読み込みを待つ間に今の文書が変わりうるので、差し替えの直前に検査したい呼び手(外からの操作)は、これと <see cref="ActivateScene"/> に分けて呼ぶ。
        /// 読み込みの後に同じシーンが既にアクティブなら(並行して開かれた)、組み直さず <see cref="ActiveDocument"/> を返す(呼び手はそれを有効化しない)。
        /// </summary>
        Task<EntityDocument?> PrepareSceneAsync(AssetId scene, CancellationToken cancellationToken = default);

        /// <summary>
        /// <see cref="PrepareSceneAsync"/> で組んだ文書をアクティブにする(同期。今の文書の履歴・購読・セッションを外し、この文書を登録する)。
        /// 今の文書に未保存の変更がある・操作の途中かの検査は呼び手の責任(GUI は保存を聞く。外からの操作は拒否する)。
        /// </summary>
        void ActivateScene(EntityDocument document, AssetId scene);

        /// <summary>アクティブシーンが切り替わったとき。</summary>
        event Action? ActiveSceneChanged;

        /// <summary>シーン内容(エンティティの追加/削除/改名など)が変わったとき(粗い通知)。</summary>
        event Action? SceneContentChanged;

        /// <summary>編集が適用されたとき、その差分(購読側=Outliner 等が該当ノードだけ更新するため)。</summary>
        event Action<SceneChangeBatch>? Edited;

        /// <summary>空のシーンを新規作成してアクティブにする(in-memory。アセット未保存)。</summary>
        void NewEmptyScene(string name);

        /// <summary>
        /// アクティブなレベルを「名前を付けて保存」する(まだファイルを持たない = <see cref="ActiveSceneId"/> 無効のとき)。
        /// 新 id で書き出し、開いている document/セッションをその id に付け替える(undo 履歴は保つ。再ロードしない)。
        /// 成功で新パス、失敗(フォルダ不在等)で null。既に id を持つレベルには使わない(通常の保存経路へ)。
        /// </summary>
        Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName);

        /// <summary>アクティブシーンの内容が変わったことを通知する(エンティティ追加など編集操作の後に呼ぶ)。</summary>
        void NotifyContentChanged();
    }

    internal sealed class SceneService : ISceneService
    {
        private readonly IAssetManager _assets;
        private readonly IUndoRedo _undo;
        private readonly IAssetSessionRegistry _sessions; // 開いているセッションを id で引けるよう登録
        private readonly Reflection.Entities.EntityFactory? _entityFactory; // Level 永続化の Hydrate/Capture(null=省略)
        // ドキュメントに載るモジュール拡張(派生エンティティの所有者)。DI に登録されたものが全部入る。
        // Core は中身を知らない(Prefab 等は自分のモジュールでここへ登録する)。
        private readonly IEntityDocumentExtension[] _extensions;
        private readonly IAssetTools? _tools; // 名前を付けて保存(新規ファイル書き出し)。null = ヘッドレス等で不可
        private readonly IEntityDocumentRegistry? _documents; // 開いている文書の id 索引(外からの操作の窓口)。null = 登録しない(テスト)
        private EntityDocument? _document;

        public SceneService(IAssetManager assets, IUndoRedo undo, IAssetSessionRegistry sessions,
            Reflection.Entities.EntityFactory? entityFactory = null,
            IEnumerable<IEntityDocumentExtension>? extensions = null,
            IAssetTools? tools = null,
            IEntityDocumentRegistry? documents = null)
        {
            _assets = assets;
            _undo = undo;
            _sessions = sessions;
            _entityFactory = entityFactory;
            _extensions = extensions?.ToArray() ?? Array.Empty<IEntityDocumentExtension>();
            _tools = tools;
            _documents = documents;
        }

        public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName)
        {
            if (_document == null || _tools == null || ActiveSceneId.IsValid || string.IsNullOrWhiteSpace(baseName))
            {
                return Task.FromResult<string?>(null);
            }
            EntityAsset asset = _document.Asset;
            if (asset is not LevelAsset level)
            {
                return Task.FromResult<string?>(null);
            }
            level.Name = baseName;
            // シリアライズ直前に編集モデルの状態を永続フィールドへ退避(通常保存と同じ手順)。
            _document.Session.PrepareForSave();
            string? path = _tools.SaveAsNewAsset(level, targetFolderVirtual, baseName, _document.Session.EditorMetadata, out AssetId newId);
            if (path == null)
            {
                return Task.FromResult<string?>(null);
            }
            // id の付け替え: セッション登録は id キーなので、旧(無効 id)を外してから Register で id を注入し直す。
            _sessions.Unregister(_document.AssetId);
            _assets.Register(newId, level); // asset.AssetId = newId(+ 変更観測)
            _sessions.Register(_document.Session);
            _documents?.Register(_document); // id が決まったので台帳からも引けるようにする
            _document.ClearDirty();
            ActiveSceneId = newId;
            ActiveSceneChanged?.Invoke();
            return Task.FromResult<string?>(path);
        }

        // SceneService が開くのは常にレベル(Prefab は別の document を開く)。
        public LevelAsset? ActiveScene => _document?.Asset as LevelAsset;

        public EntityDocument? ActiveDocument => _document;

        public AssetId ActiveSceneId { get; private set; }

        public event Action? ActiveSceneChanged;

        public event Action? SceneContentChanged;

        public event Action<SceneChangeBatch>? Edited;

        public void NewEmptyScene(string name)
        {
            var asset = new LevelAsset { Name = name };
            if (_entityFactory != null)
            {
                asset.BindSchema(_entityFactory.Registry); // 新規レベルも保存時に Capture できるように
            }
            SetDocument(new EntityDocument(asset, _undo, _extensions), default);
        }

        public void NotifyContentChanged() => SceneContentChanged?.Invoke();

        public async Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default)
        {
            // 計測(EditorPerfMeasurement.md §2): Level.Open は UI 起点の経過時間(背景の読み込みを await する間も含む)。
            using System.Diagnostics.Activity? open =
                Diagnostics.EditorTelemetry.Level.StartActivity(Diagnostics.EditorTelemetry.Spans.LevelOpen);
            open?.SetTag("level", scene.ToString());
            EntityDocument? document = await PrepareSceneAsync(scene, cancellationToken);
            if (document == null)
            {
                return false;
            }
            if (!ReferenceEquals(document, _document))
            {
                ActivateScene(document, scene);
            }
            return true;
        }

        public void ActivateScene(EntityDocument document, AssetId scene) => SetDocument(document, scene);

        public async Task<EntityDocument?> PrepareSceneAsync(AssetId scene, CancellationToken cancellationToken = default)
        {
            // Level は重い。id 解決 + 読み込み + デシリアライズは IAssetManager の非同期 API(背景スレッド)へ。
            // await は既定で現在の文脈(UI)を捕捉して再開するので、状態更新とイベントは UI スレッドで行われる。
            AssetHandle<LevelAsset> handle = await _assets.LoadAssetAsync<LevelAsset>(scene, cancellationToken);
            if (!_assets.TryGet(handle, out LevelAsset world))
            {
                return null; // 無効ハンドル(id 未解決 / 型不一致)→ 失敗。
            }
            if (_document != null && ActiveSceneId == scene)
            {
                // 読み込みを待つ間に同じシーンが開かれた(並行する操作・GUI)。アセットはキャッシュで共有なので、文書を組み直すと
                // 開いている文書の派生個体を剥がして作り直し、その索引と木が食い違う。
                return _document;
            }

            // 永続 DTO → 実体モデル(Entity/ComponentInstance)の再構築 + 保存用スキーマの bind。
            // (factory 無し=テスト/ヘッドレスでは DTO のまま=Persisted getter が劣化なしで返す)。
            if (_entityFactory != null)
            {
                using (Diagnostics.EditorTelemetry.Level.StartActivity(Diagnostics.EditorTelemetry.Spans.LevelHydrate))
                {
                    LevelPersistence.Hydrate(world, _entityFactory);
                }
            }

            // world は LoadAssetAsync→Register で自身の id を持つ。EntityDocument へ id を渡す必要はない。
            using (Diagnostics.EditorTelemetry.Level.StartActivity(Diagnostics.EditorTelemetry.Spans.LevelBuildDocument))
            {
                return new EntityDocument(world, _undo, _extensions);
            }
        }

        // 開いている document を差し替え、編集の Changed を SceneContentChanged へ橋渡しする(Outliner 再取得の起点)。
        private void SetDocument(EntityDocument document, AssetId sceneId)
        {
            // The shell currently shares one history with several asset editors. Replacing the
            // scene ends that history's lifetime, so callbacks cannot edit an inactive document.
            // SaveAs rebinds the same document directly and deliberately keeps its history.
            _undo.Clear();
            if (_document != null)
            {
                _document.Changed -= OnDocumentChanged;
                _sessions.Unregister(_document.AssetId);
                _documents?.Unregister(_document);
            }
            _document = document;
            _document.Changed += OnDocumentChanged;
            // このレベルのセッションを id で引けるよう登録する。これで型に依らない「id で保存」
            // (コンテンツブラウザ等 → IAssetManager.SaveAsync)がシーンにも効き、dirty の
            // id 索引ミラー(ブラウザの未保存バッジ)も AssetManager が登録に応じて自動配線する。
            _sessions.Register(_document.Session);
            _documents?.Register(_document);
            ActiveSceneId = sceneId;
            ActiveSceneChanged?.Invoke();
        }

        private void OnDocumentChanged(SceneChangeBatch batch)
        {
            Edited?.Invoke(batch);       // 差分(Outliner の incremental 更新)
            SceneContentChanged?.Invoke(); // 粗い通知(タイトル/ビューポート等)
        }
    }
}
