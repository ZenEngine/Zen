using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Services;

namespace ZenEditor.Core.Assets
{
    public sealed class AssetManager : IAssetManager
    {
        private readonly Dictionary<AssetId, Asset> _assets = new();
        private readonly HashSet<AssetId> _dirty = new();
        private readonly AssetSerializer _serializer;
        private readonly IAssetRegistry _registry;          // id → 仮想パス解決(load/save-by-id)に使う
        private readonly IContentMount _mount;              // 仮想パス → 実ファイルパス
        private readonly IContentStore _contentStore;       // 仮想パスへの書き込み(保存)
        private readonly IAssetSessionRegistry _sessions;   // asset → 編集セッション(保存の引き当て)

        public AssetManager(IAssetTypeRegistry types, IAssetRegistry registry, IContentMount mount, IContentStore contentStore, IAssetSessionRegistry sessions)
        {
            _serializer = new AssetSerializer(types);
            _registry = registry;
            _mount = mount;
            _contentStore = contentStore;
            _sessions = sessions;
        }

        /// <summary>.znasset(実パス)からアセットを復元する(プロパティ + 遅延 bulk)。UI スレッド同期。</summary>
        public Asset? Load(string realPath) => _serializer.Read(realPath);

        /// <summary>
        /// 型付き id からアセットを非同期ロードして実行時ハンドルを返す。重い Level 等を背景スレッドへ
        /// 逃がす。既にロード済みなら再読込せずキャッシュ済みハンドルを返す(冪等)。id が解決できない/
        /// ディスク上の型が <typeparamref name="T"/> でない場合は無効ハンドル(<c>default</c>)を返す。
        /// </summary>
        public async System.Threading.Tasks.Task<AssetHandle<T>> LoadAssetAsync<T>(
            AssetId<T> id, System.Threading.CancellationToken cancellationToken = default) where T : Asset
        {
            // 1. キャッシュ再利用(冪等)。同 id がロード済みなら handle だけ返す。
            if (_assets.TryGetValue(id.Value, out Asset? cached) && cached is T)
            {
                return new AssetHandle<T>(id.Value);
            }

            // 2. id → 索引 → 仮想パス → 実パス。いずれか失敗で無効ハンドル。
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return default;
            }

            // 3. 背景でデシリアライズ(重い Level)。Read は共有可変状態なしでスレッドセーフ。
            Asset? loaded = await System.Threading.Tasks.Task.Run(() => _serializer.Read(realPath), cancellationToken);

            // 4. await 後(= 呼び出し元の UI 文脈)で型チェック + キャッシュ登録。型不一致は無効ハンドル。
            if (loaded is not T typed)
            {
                return default;
            }
            return Register(id.Value, typed);
        }

        /// <summary>アセット → .znasset バイト列。</summary>
        public byte[] Serialize(Asset asset, AssetId id, string? editorMetadata) =>
            _serializer.Write(asset, id, editorMetadata);

        /// <summary>
        /// 編集中のアセットを .znasset へ保存する。開いているセッションを asset から引き当て、実型で
        /// シリアライズしてコンテンツストアへ上書きし、dirty を解除する。型に依らない(LevelAsset/テクスチャ等)。
        /// </summary>
        public async Task SaveAsync(Asset assetToSave)
        {
            AssetId id = assetToSave.AssetId;
            if (!id.IsValid)
            {
                throw new InvalidOperationException("Cannot save: the asset has no id (new/unsaved asset).");
            }
            AssetRecord record = _registry.GetAsset(id);
            // シーン等はセッション(LevelDocument)を持つ。あれば EditorMetadata を焼き、保存後に document の
            // dirty も解除する。単純アセット(テクスチャ等)はセッション不要 — dirty は AssetManager が持つ。
            IAssetSession? session = _sessions.TryGet(id, out IAssetSession s) ? s : null;

            byte[] bytes = _serializer.Write(assetToSave, id, session?.EditorMetadata);
            await _contentStore.OverwriteAsync(record.Path, bytes);

            ClearDirty(id);        // 未保存バッジ(id 索引)を解除
            session?.MarkSaved();  // セッションを持つ編集(シーン)はその dirty も解除
            Saved?.Invoke(id);     // 保存の観測点(SceneSync がランタイムのホットリロードを駆動する)
        }

        public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset
        {
            if (!id.IsValid)
            {
                throw new ArgumentException("AssetId must be valid.", nameof(id));
            }

            asset.SetAssetId(id); // ロード/登録したアセットは自身の id を持つ
            // ロード済みアセットを観測し、プロパティ編集(ObservableObject)で自動 dirty にする(UE の
            // Modify/PostEditChangeProperty 相当)。これで各アセットエディタが個別に dirty 配線をしなくてよい。
            // 初期ロード中の値設定は Register より前(デシリアライズ時)に済むので、ここで購読しても誤 dirty しない。
            if (!_assets.ContainsKey(id))
            {
                asset.PropertyChanged += (_, _) => MarkDirty(id);
            }
            _assets[id] = asset;
            return new AssetHandle<T>(id);
        }

        public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset
        {
            if (TryGetUntyped(handle.Untyped, out Asset untyped) && untyped is T typed)
            {
                asset = typed;
                return true;
            }

            asset = default!;
            return false;
        }

        public T Get<T>(AssetHandle<T> handle) where T : Asset
        {
            if (TryGet(handle, out T asset))
            {
                return asset;
            }

            throw new KeyNotFoundException($"Asset is not loaded or has a different type: {handle.Id}");
        }

        public bool TryGetUntyped(AssetHandle handle, out Asset asset) =>
            _assets.TryGetValue(handle.Id, out asset!);

        // ===== Dirty ファサード(真実は編集セッション側。ここは id 索引のミラー) =====

        public event Action<AssetDirtyChanged>? DirtyChanged;

        /// <summary>アセットが .znasset へ保存されたとき(id)。保存起点の同期(ホットリロード)用。</summary>
        public event Action<AssetId>? Saved;

        public bool IsDirty(AssetId id) => _dirty.Contains(id);

        public void MarkDirty(AssetId id)
        {
            if (id.IsValid && _dirty.Add(id))
            {
                DirtyChanged?.Invoke(new AssetDirtyChanged(id, true));
            }
        }

        public void ClearDirty(AssetId id)
        {
            if (_dirty.Remove(id))
            {
                DirtyChanged?.Invoke(new AssetDirtyChanged(id, false));
            }
        }
    }
}
