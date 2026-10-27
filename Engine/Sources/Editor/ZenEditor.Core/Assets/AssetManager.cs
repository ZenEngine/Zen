using System;
using System.Linq;
using System.Collections.Generic;
using System.ComponentModel;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Services;

namespace ZenEditor.Core.Assets
{
    public sealed class AssetManager : IAssetManager
    {
        private readonly Dictionary<AssetId, Asset> _assets = new();
        private readonly HashSet<AssetId> _dirty = new();
        // Register が張る PropertyChanged 購読(id ごとに 1 本)。同 id の差し替え(リインポート等)で
        // 旧インスタンスから確実に外し、新インスタンスへ張り替えるためにインスタンスと対で覚える。
        private readonly Dictionary<AssetId, (Asset Asset, PropertyChangedEventHandler Handler)> _observed = new();
        // 進行中の読み込み(id ごと)。同 id の同時ロードを 1 本に合流させ、二重デシリアライズと
        // Register の競合を防ぐ。呼び出し/継続とも UI スレッド前提(このクラス全体の前提と同じ)。
        private readonly Dictionary<AssetId, Task<Asset?>> _pendingLoads = new();
        // セッション dirty → id 索引ミラーの購読(セッションごとに 1 本、解除用に覚える)。
        private readonly Dictionary<IAssetSession, Action<bool>> _sessionMirrors = new();
        private readonly AssetSerializer _serializer;                   // Asset ⇄ .znasset(型分岐なし)
        private readonly IAssetRegistry _registry;          // id → 仮想パス解決(load/save-by-id)に使う
        private readonly IContentMount _mount;              // 仮想パス → 実ファイルパス
        private readonly IContentStore _contentStore;       // 仮想パスへの書き込み(保存)
        private readonly IAssetSessionRegistry _sessions;   // asset → 編集セッション(保存の引き当てと dirty の真実)

        public AssetManager(AssetSerializer serializer, IAssetRegistry registry, IContentMount mount, IContentStore contentStore, IAssetSessionRegistry sessions)
        {
            _serializer = serializer;
            _registry = registry;
            _mount = mount;
            _contentStore = contentStore;
            _sessions = sessions;
            // dirty の真実はセッション(あれば)。登録/解除に合わせて id 索引(ミラー)への配線を
            // ここで一括して張り替える。エディタごと(SceneService 等)の手動橋渡しを不要にする。
            _sessions.SessionRegistered += OnSessionRegistered;
            _sessions.SessionUnregistered += OnSessionUnregistered;
        }

        /// <summary>
        /// 型付き id からアセットを非同期ロードして実行時ハンドルを返す。重い Level 等を背景スレッドへ
        /// 逃がす。既にロード済みなら再読込せずキャッシュ済みハンドルを返す(冪等)。同 id の読み込みが
        /// 進行中なら合流する(二重デシリアライズしない)。id が解決できない/ディスク上の型が
        /// <typeparamref name="T"/> でない場合は無効ハンドル(<c>default</c>)を返す。
        /// </summary>
        public async Task<AssetHandle<T>> LoadAssetAsync<T>(
            AssetId id, CancellationToken cancellationToken = default) where T : Asset
        {
            // 1. キャッシュ再利用(冪等)。同 id がロード済みなら handle だけ返す。
            if (_assets.TryGetValue(id, out Asset? cached) && cached is T)
            {
                return new AssetHandle<T>(id);
            }

            // 2. id → 索引 → 仮想パス → 実パス。いずれか失敗で無効ハンドル。
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return default;
            }

            // 3. 背景でデシリアライズ(重い Level)。Read は共有可変状態なしでスレッドセーフ。
            //    進行中の同 id ロードがあれば合流する。タスクは他の呼び出し元と共有なので、この呼び出しの
            //    キャンセルは自分の待機だけを解く(WaitAsync)。
            if (!_pendingLoads.TryGetValue(id, out Task<Asset?>? pending))
            {
                string path = realPath;
                pending = Task.Run(() =>
                {
                    using System.Diagnostics.Activity? activity =
                        Diagnostics.EditorTelemetry.Level.StartActivity(Diagnostics.EditorTelemetry.Spans.AssetRead);
                    return _serializer.Read(path);
                });
                _pendingLoads[id] = pending;
            }
            Asset? loaded;
            try
            {
                loaded = await pending.WaitAsync(cancellationToken);
            }
            finally
            {
                // 自分の待っていたタスクだけ片付ける(キャンセル脱出後に始まった新ロードを消さない)。
                if (_pendingLoads.TryGetValue(id, out Task<Asset?>? current) && ReferenceEquals(current, pending))
                {
                    _pendingLoads.Remove(id);
                }
            }

            // 4. await 後(= UI 文脈)で型チェック + キャッシュ登録。合流した別呼び出しが先に登録済みなら
            //    それを使う(インスタンスを増やさない)。型不一致は無効ハンドル。
            if (_assets.TryGetValue(id, out cached) && cached is T)
            {
                return new AssetHandle<T>(id);
            }
            if (loaded is not T typed)
            {
                return default;
            }
            return Register(id, typed);
        }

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
            // シーン等はセッション(EntityDocument)を持つ。あれば EditorMetadata を焼き、保存後に document の
            // dirty も解除する。単純アセット(テクスチャ等)はセッション不要 — dirty は AssetManager が持つ。
            IAssetSession? session = _sessions.TryGet(id, out IAssetSession s) ? s : null;

            if (session != null)
            {
                // セッションが持つ実体と保存対象が別インスタンスだと、「PrepareForSave で退避した先」と
                // 「実際に書き出す先」がずれて編集が黙って消える。id が同じなら実体も同じであること。
                if (!ReferenceEquals(session.Asset, assetToSave))
                {
                    throw new InvalidOperationException(
                        $"Save target is not the instance held by the open session (asset {id}). " +
                        "Save the session's asset instance.");
                }
                // シリアライズの直前。編集モデルにしか無い状態(派生ツリー由来の上書き等)をここで
                // アセットの永続フィールドへ退避する。この後の Capture は派生を除外する。
                session.PrepareForSave();
            }

            // セッションがヘッダのメタを持たない(シーンの文書は asset だけで組む)なら、今のファイルのものを引き継ぐ(取り込みの記録などを保存で消さない)。
            string? editorMetadata = session?.EditorMetadata ?? ReadEditorMetadataOnDisk(record.Path);
            byte[] bytes = _serializer.Write(assetToSave, id, editorMetadata);
            await _contentStore.OverwriteAsync(record.Path, bytes);

            ClearDirty(id);        // 未保存バッジ(id 索引)を解除
            session?.MarkSaved();  // セッションを持つ編集(シーン)はその dirty も解除
            Saved?.Invoke(id);     // 保存の観測点(SceneSync がランタイムのホットリロードを駆動する)
        }

        /// <summary>
        /// <see cref="SaveAsync"/> を経ない .znasset 上書き(その場リインポート等)の事後処理。
        /// ロード済みならキャッシュを新インスタンスへ差し替え(未ロードなら差し替えない)、dirty と
        /// セッションを保存済みにし、<see cref="Saved"/> を発火してホットリロードへ繋ぐ。
        /// ディスクを直接書く経路は必ずこれを呼び、キャッシュ/バッジ/ランタイムの取り残しを防ぐ。
        /// </summary>
        public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null)
        {
            if (!id.IsValid)
            {
                return;
            }
            if (reloaded != null && _assets.ContainsKey(id))
            {
                Register(id, reloaded); // 旧インスタンスの PropertyChanged 購読は Register が張り替える
            }
            ClearDirty(id);
            if (_sessions.TryGet(id, out IAssetSession session))
            {
                session.MarkSaved();
            }
            Saved?.Invoke(id);
        }

        private string? ReadEditorMetadataOnDisk(string virtualPath) =>
            _mount.TryResolve(virtualPath, out string real) && !string.IsNullOrEmpty(real) && AssetFile.TryReadHeader(real, out AssetFileHeader header)
                ? header.EditorMetadata
                : null;

        public void Replace(AssetId id, Asset asset, string? editorMetadata)
        {
            if (!id.IsValid)
            {
                throw new InvalidOperationException("Cannot replace: the asset has no id.");
            }
            AssetRecord record = _registry.GetAsset(id);
            if (!_mount.TryResolve(record.Path, out string real) || string.IsNullOrEmpty(real))
            {
                throw new System.IO.FileNotFoundException($"Cannot resolve asset path for replace: {record.Path}");
            }
            // 同期で書く(SaveAsync と違い await を挟まない): 呼び出し側の検査(タブ・未保存・ストローク)からロード済み実体の差し替えまでが
            // メインスレッドの 1 区間。間に await があると、その隙に GUI が旧実体を編集したりタブを開いたりでき、差し替えで消える。
            System.IO.File.WriteAllBytes(real, _serializer.Write(asset, id, editorMetadata));
            NotifyExternalOverwrite(id, asset);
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
            if (_observed.TryGetValue(id, out (Asset Asset, PropertyChangedEventHandler Handler) old))
            {
                if (ReferenceEquals(old.Asset, asset))
                {
                    _assets[id] = asset;
                    return new AssetHandle<T>(id);
                }
                // 同 id の差し替え(リインポート/同時ロードの合流): 旧インスタンスの購読を外してから
                // 新インスタンスへ張り替える(外さないと破棄済みインスタンスの編集で誤 dirty し、
                // 新インスタンスは購読されず編集しても dirty が立たない)。
                old.Asset.PropertyChanged -= old.Handler;
            }
            PropertyChangedEventHandler handler = (_, _) => OnAssetEdited(id);
            asset.PropertyChanged += handler;
            _observed[id] = (asset, handler);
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

        // ===== Dirty(id 索引) =====
        // 所有権: セッション(開いている編集)があればそれが真実で、ここはミラー(配線は下の
        // OnSessionRegistered)。セッションを持たない単純アセット(テクスチャ等)はここが真実。

        public event Action<AssetDirtyChanged>? DirtyChanged;

        /// <summary>アセットが .znasset へ保存されたとき(id)。保存起点の同期(ホットリロード)用。</summary>
        public event Action<AssetId>? Saved;

        public bool IsDirty(AssetId id) => _dirty.Contains(id);

        public IReadOnlyCollection<AssetId> DirtyAssets => _dirty.ToArray();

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

        // プロパティ編集の自動 dirty。セッションが開いていればそこへ流す(真実はセッション →
        // 下のミラー配線経由で id 索引にも立つ)。無ければ id 索引を直接立てる。
        private void OnAssetEdited(AssetId id)
        {
            if (_sessions.TryGet(id, out IAssetSession session))
            {
                session.MarkDirty();
            }
            else
            {
                MarkDirty(id);
            }
        }

        private void OnSessionRegistered(IAssetSession session)
        {
            Action<bool> mirror = dirty =>
            {
                if (dirty)
                {
                    MarkDirty(session.AssetId);
                }
                else
                {
                    ClearDirty(session.AssetId);
                }
            };
            session.DirtyChanged += mirror;
            _sessionMirrors[session] = mirror;
            if (session.IsDirty)
            {
                MarkDirty(session.AssetId); // 既に dirty なセッションの登録でも索引が追随する
            }
        }

        private void OnSessionUnregistered(IAssetSession session)
        {
            if (_sessionMirrors.Remove(session, out Action<bool>? mirror))
            {
                session.DirtyChanged -= mirror;
            }
            // dirty は解除しない: キャッシュ済みアセットに未保存編集が残っている事実は変わらないため、
            // バッジは立てたままにする(保存 or 外部上書き通知で解除される)。
        }
    }
}
