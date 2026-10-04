using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Diagnostics;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Sync
{
    /// <summary>
    /// EntityDocument ⇄ Runtime replica の同期境界(Level スケール)。EntityId を越境キーにし、編集を差分コマンドで
    /// 送り、Runtime 発の変更を <see cref="EntityDocument.ApplyRemoteChange"/> で取り込む。echo は <see cref="ChangeStamp"/>
    /// の SessionId / Origin で抑止し、適用方向は <see cref="Mode"/> で切り替える。
    ///
    /// 注意: 実 Runtime(gRPC/C++ 受信側)は未実装。本サービスは fake ループバックでの検証用 + 配線準備。
    /// </summary>
    public sealed class SceneSyncService : IDisposable
    {
        private readonly ISceneSyncBridge _bridge;
        private readonly TypeRegistry? _schema;                 // コンポーネント fields の直列化に使う(null=送らない)
        private readonly ISyncAssetPathResolver? _assetPaths;   // 参照アセット Guid → 絶対パス(null=送らない)
        private readonly HashSet<AssetId> _sentAssetPaths = new(); // セッション内 dedupe(同じマッピングは再送しない)
        private readonly Guid _sessionId = Guid.NewGuid();
        private ulong _sequence;
        private EntityDocument? _document;
        // ループ防止の主役は per-change の origin(SceneChangeBatch.FromRemote)。これは主役から降格した
        // **再入ガードの最終安全弁**で、remote 適用中に ResyncEntityComponents 等が走らないようにするだけ。
        private bool _applyingRemote;

        // ===== 非同期 asset path 解決(cook-on-resolve を UI スレッドから外す)=====
        // resolver の解決は material の Slang コンパイル / texture の BC 圧縮など秒単位かかり得る。
        // resolveContext(UI の SynchronizationContext)が与えられたら、解決はバックグラウンドで
        // **論理コア数を上限に並列**に行い(要求同士の並列 + 1 要求内の依存の波並列)、
        // 送信と dedupe 更新だけを UI スレッドへ戻す。null なら従来どおり同期(テスト/ヘッドレス)。
        // resolver(AssetPathResolver)は同一 id を自前で直列化し、異なる id の同時 cook を許す契約。
        // deps-first の順序は「並列で依存グラフを発見 → 単一スレッドで post-order に並べる」で保証する
        // (並列に拾った順を直接送ると、共有依存が親より後に並び得る)。
        private readonly SynchronizationContext? _resolveContext;
        private readonly IProgressService? _progress;              // cook 進捗(null=テスト/ヘッドレス)
        private readonly HashSet<AssetId> _pendingAssetPaths = new(); // 解決中(二重投入防止。UI スレッドのみ触る)
        private int _asyncResolvesInFlight; // 非同期経路(cook-on-resolve)で解決中の要求数(UI スレッドのみ触る)

        /// <summary>
        /// 非同期経路(バックグラウンドの cook-on-resolve)で解決中の要求数。0 = 結果の <c>RegisterAssetPath</c> 送信まで
        /// 全部終わった(解決コンテキスト上で読むこと)。計測・テスト用(EditorPerfMeasurement.md §3.1)。
        /// </summary>
        public int PendingAssetResolves => _asyncResolvesInFlight;

        /// <summary>
        /// 非同期経路の解決中の要求数が 0 になったとき(結果を解決コンテキスト上で送り終えた直後に、同じコンテキスト上で呼ばれる)。
        /// 失敗した解決もここで「終わった」に数える(成否は resolver 側で見る)。計測・テスト用。
        /// </summary>
        public event Action? AssetResolvesSettled;
        private bool _disposed;

        // cook(Slang コンパイル/BC 圧縮)の進捗集計。UI スレッド(resolveContext)のみ触る。
        // 単一ハンドルを使い回し、キューが枯れたら終了する(バーが自然に消える)。
        private IProgressHandle? _cookProgress;
        private int _cookQueued;
        private int _cookDone;

        // エディタの一時非表示(目アイコン)。document に無い(Undo/Dirty 外)状態なので、別途購読して送る。
        private readonly IEntityVisibilityService? _visibility;

        // 起動構成(GameFramework.md §3)の読み口。レベル設定はドキュメント拡張、プロジェクト設定は設定ファイル。
        // どちらも document の変更コマンドに乗らないので、別途購読して送る(null = 送らない。テスト/ヘッドレス)。
        private readonly LevelSettingsExtension? _levelSettings;
        private readonly IGameSettingsSource? _gameSettings;

        public SceneSyncService(ISceneSyncBridge bridge, TypeRegistry? schema = null,
            ISyncAssetPathResolver? assetPaths = null, SynchronizationContext? resolveContext = null,
            IProgressService? progress = null, IEntityVisibilityService? visibility = null,
            LevelSettingsExtension? levelSettings = null, IGameSettingsSource? gameSettings = null)
        {
            _bridge = bridge;
            _schema = schema;
            _assetPaths = assetPaths;
            _resolveContext = resolveContext;
            _progress = progress;
            _visibility = visibility;
            _bridge.Received += OnReceived;
            if (_visibility != null)
            {
                _visibility.EditorHiddenChanged += OnEditorHiddenChanged;
            }
            _levelSettings = levelSettings;
            _gameSettings = gameSettings;
            if (_levelSettings != null)
            {
                _levelSettings.Changed += OnLevelSettingsChanged;
            }
            if (_gameSettings != null)
            {
                _gameSettings.Changed += OnGameSettingsChanged;
            }
        }

        private void OnLevelSettingsChanged(EntityDocument document)
        {
            if (ReferenceEquals(document, _document))
            {
                SendGameSettings(document);
            }
        }

        private void OnGameSettingsChanged() => SendGameSettings(_document);

        /// <summary>
        /// 起動構成を送る(全状態)。参照する Experience のパスも先に届ける(Play 開始時にランタイムが読む。依存の Body Prefab も
        /// deps-first で一緒に登録される)。どちらの読み口も無ければ送らない。<paramref name="document"/> = null はレベルが
        /// 開かれていない(レベル設定 = 継承)。
        /// </summary>
        private void SendGameSettings(EntityDocument? document)
        {
            if (_levelSettings == null && _gameSettings == null)
            {
                return;
            }
            LevelSettings level = document != null && _levelSettings != null ? _levelSettings.Get(document) : new LevelSettings();
            AssetId project = _gameSettings?.ProjectExperience ?? AssetId.Empty;
            foreach (AssetId experience in new[] { level.ReferencedExperience, project })
            {
                if (experience.IsValid)
                {
                    SendAssetPathById(experience);
                }
            }
            _bridge.Send(new GameSettingsMsg(NextStamp(ChangeOrigin.Editor), level.Experience, level.ReferencedExperience,
                project, _gameSettings?.ProjectDefaultRules ?? string.Empty,
                _gameSettings?.CollisionChannels ?? Array.Empty<CollisionChannelInfo>(),
                _gameSettings?.CollisionPresets ?? Array.Empty<CollisionPresetInfo>()));
        }

        /// <summary>
        /// レベルが開かれていないときの空のスナップショット(Begin + 起動構成 + End)。ランタイムは Play をスナップショットの
        /// 受信完了まで待つ(GameFramework.md §4 の 0)ので、レベルが無くても 1 回は送って待ちを解く。
        /// </summary>
        public void SendEmptySnapshot()
        {
            if (_document != null)
            {
                _document.Changed -= OnLocalChanged;
                _document = null;
            }
            _sentAssetPaths.Clear();
            _bridge.Send(new BeginLoadLevel(NextStamp(ChangeOrigin.Editor), AssetId.Empty));
            SendGameSettings(null);
            _bridge.Send(new EndLoadLevel(NextStamp(ChangeOrigin.Editor)));
        }

        /// <summary>目アイコン(一時非表示)の変更 → ランタイムへ現在の 2 ビットを送る(document は触らない)。</summary>
        private void OnEditorHiddenChanged(IReadOnlyList<EntityId> ids)
        {
            if (_document is not { } document)
            {
                return;
            }
            foreach (EntityId id in ids)
            {
                if (document.Index.TryGetEntity(id, out Entity entity))
                {
                    _bridge.Send(new SetEntityVisibilityMsg(
                        NextStamp(ChangeOrigin.Editor), id, entity.Visible, _visibility!.IsEditorHidden(id)));
                }
            }
        }

        /// <summary>同期方向のモード(既定 Edit = Runtime 発を受けない)。</summary>
        public SceneSyncMode Mode { get; set; } = SceneSyncMode.Edit;

        /// <summary>このエディタセッションの ID(自分のコマンドの echo 判定に使う)。</summary>
        public Guid SessionId => _sessionId;

        /// <summary>
        /// 現在のドキュメントのフルスナップショットを再送する(play 停止時の巻き戻し等)。
        /// ランタイム側は BeginLoad で World を畳んでから再構築するため、スクリプトが動かした
        /// transform 等も編集時状態(エディタ文書=真実)へ戻る。未 Attach なら no-op。
        /// </summary>
        public void ResendSnapshot()
        {
            if (_document is { } document)
            {
                SendSnapshot(document);
            }
        }

        /// <summary>ドキュメントを同期対象にし、初期スナップショットを送る。</summary>
        public void Attach(EntityDocument document)
        {
            if (_document != null)
            {
                _document.Changed -= OnLocalChanged;
            }
            _document = document;
            _document.Changed += OnLocalChanged;
            SendSnapshot(document);
        }

        private ChangeStamp NextStamp(ChangeOrigin origin) => new(_sessionId, ++_sequence, origin);

        // ===== スナップショット(Begin..Spawn*..End)。Spawn は親+index を持つので attach は不要 =====
        public void SendSnapshot(EntityDocument document)
        {
            // フルスナップショットは全状態の再送。asset path の dedupe もリセットし、RegisterAssetPath を
            // 確実に再送する。これをしないと「接続前に開く/ランタイム再起動」で RegisterAssetPath だけ取りこぼされ、
            // ランタイムが mesh の Guid→パスを知れず解決に失敗する(無音で描画されない)。
            using System.Diagnostics.Activity? activity =
                EditorTelemetry.SceneSync.StartActivity(EditorTelemetry.Spans.SceneSyncSnapshot);
            _sentAssetPaths.Clear();
            _bridge.Send(new BeginLoadLevel(NextStamp(ChangeOrigin.Editor), document.AssetId));
            foreach (Entity root in document.Asset.Entities)
            {
                SendSpawnRecursive(document, root, EntityId.None);
            }
            // オブジェクト参照の 2 パス目: 参照先が参照元より後ろに並んでいると、1 パス目の時点ではランタイムが相手を
            // まだ知らない。全個体を送り終えてから、参照を持つコンポーネントだけ送り直す(Attach は upsert)。
            ResendReferrers(document, targets: null);
            SendGameSettings(document); // 起動構成(Entity ではないのでスナップショットの末尾で全状態を送る)
            _bridge.Send(new EndLoadLevel(NextStamp(ChangeOrigin.Editor)));
        }

        private void SendSpawnRecursive(EntityDocument document, Entity entity, EntityId parent)
        {
            int index = document.SiblingList(parent).IndexOf(entity);
            _bridge.Send(new SpawnEntity(NextStamp(ChangeOrigin.Editor), entity.Id, parent, index, entity.Name, entity.Visible));
            // 一時非表示(目アイコン)は Spawn に乗らない(永続でない)ので、スナップショットでは別途送る。
            if (_visibility != null && _visibility.IsEditorHidden(entity.Id))
            {
                _bridge.Send(new SetEntityVisibilityMsg(NextStamp(ChangeOrigin.Editor), entity.Id, entity.Visible, true));
            }
            SendComponents(entity);
            _bridge.Send(new EntityReadyMsg(NextStamp(ChangeOrigin.Editor), entity.Id)); // 完成 = 結線点(cooked と同じ契約)
            foreach (Entity child in entity.Children)
            {
                SendSpawnRecursive(document, child, entity.Id);
            }
        }

        /// <summary>
        /// 指定エンティティの全コンポーネントを再送し、ランタイム replica のフィールドを更新する。
        /// detail panel のプロパティ編集(ライト色など)は document の変更コマンドを経由せず値スロットへ直接書くため、
        /// 差分同期(<see cref="OnLocalChanged"/>)に乗らない。編集検知側(ScenePropertyDirtyContribution)から本メソッドを
        /// 呼んで即時反映する。ランタイム側の AttachComponent は upsert(同型があれば上書き)なので再送で重複しない。
        /// </summary>
        public void ResyncEntityComponents(EntityId owner)
        {
            if (_applyingRemote || _document is not { } document)
            {
                return; // Runtime 発の適用中は送り返さない
            }
            if (document.Index.TryGetEntity(owner, out Entity entity))
            {
                SendComponents(entity);
            }
        }

        // ===== コンポーネント随伴(Spawn 直後/追加時)。fields は ZTFS v2(名前キー)でランタイム reflection が適用 =====
        private void SendComponents(Entity entity)
        {
            foreach (ComponentInstance component in entity.Components)
            {
                SendComponent(entity.Id, component);
            }
        }

        private void SendComponent(EntityId owner, ComponentInstance component)
        {
            if (_schema == null)
            {
                return; // スキーマ未提供(テスト/ヘッドレス)ではコンポーネントを送らない
            }
            // 参照アセット(ResourceRef)の Guid → パスを先に届ける(ランタイムが lazy ロードで解決できるように)。
            SendAssetPathsFor(component);
            // オブジェクト参照は identity → セッション id の組へ変換して送る(ランタイムがハンドルへ変換する)。
            // 参照を持たない型では索引を作らない(大半のコンポーネントはここで終わる)。
            Func<SceneObjectRef, (ulong Entity, ulong Component)>? objectRefs = null;
            if (_document is { } document && HasObjectRefs(component.Type))
            {
                var index = new SceneObjectIndex(document);
                EditorTelemetry.SceneObjectIndexBuilds.Add(1);
                objectRefs = reference =>
                {
                    (Entity? entity, ComponentInstance? target) = index.Resolve(reference);
                    return entity == null ? (0UL, 0UL) : (entity.Id.Value, target?.Id.Value ?? 0UL);
                };
            }
            byte[] fields = StructValueTaggedCodec.Encode(component.Type, component.Values, _schema, objectRefs);
            _bridge.Send(new AttachComponentMsg(
                NextStamp(ChangeOrigin.Editor), owner, component.Type.Name, fields, component.Id.Value));
        }

        // 型がオブジェクト参照を持ち得るか(型ごとに 1 回だけ調べる)。
        private readonly Dictionary<ZnClass, bool> _hasObjectRefs = new();

        private bool HasObjectRefs(ZnClass type)
        {
            if (_schema == null)
            {
                return false;
            }
            if (!_hasObjectRefs.TryGetValue(type, out bool has))
            {
                has = _schema.GetAllFields(type).Any(field => SceneObjectRefs.MayContainRefs(field.Type, _schema));
                _hasObjectRefs[type] = has;
            }
            return has;
        }

        /// <summary>
        /// オブジェクト参照を持つコンポーネントを送り直す。<paramref name="targets"/> が null なら全部、非 null なら
        /// 「その個体のどれかを指している」ものだけ。
        ///
        /// 個体が(再)出現すると、それを指していた参照のセッション id が変わり得る(削除の Undo は同じ id だが、
        /// テンプレートで消して戻した派生個体は新しい id になる)。ランタイムが持つのはハンドルなので、参照元の値を
        /// 送り直して引き直させる。ランタイム側に「待ち表」を持たずに済む(エディタが identity を持っているため)。
        /// </summary>
        private void ResendReferrers(EntityDocument document, IReadOnlySet<Entity>? targets)
        {
            if (_schema == null)
            {
                return;
            }
            var index = new SceneObjectIndex(document);
            EditorTelemetry.SceneObjectIndexBuilds.Add(1);
            foreach (SceneObjectIndex.Item item in index.Items)
            {
                foreach (ComponentInstance component in item.Entity.Components)
                {
                    if (!HasObjectRefs(component.Type))
                    {
                        continue;
                    }
                    if (targets != null)
                    {
                        if (targets.Contains(item.Entity))
                        {
                            continue; // 出現した個体自身のコンポーネントは呼び出し側が送る
                        }
                        bool pointsAtTarget = SceneObjectRefs.Enumerate(component.Type, component.Values, _schema)
                            .Any(reference => index.Resolve(reference).Entity is { } entity && targets.Contains(entity));
                        if (!pointsAtTarget)
                        {
                            continue;
                        }
                    }
                    SendComponent(item.Entity.Id, component);
                }
            }
        }

        /// <summary>個体とその子孫を全部送る(コンポーネント → Ready → 子の Spawn を、親 → 子の順で)。ルートの Spawn は呼び出し側。</summary>
        private void SendSubtree(Entity entity, HashSet<Entity> appeared)
        {
            appeared.Add(entity);
            SendComponents(entity);
            _bridge.Send(new EntityReadyMsg(NextStamp(ChangeOrigin.Editor), entity.Id));
            for (int index = 0; index < entity.Children.Count; index++)
            {
                Entity child = entity.Children[index];
                _bridge.Send(new SpawnEntity(NextStamp(ChangeOrigin.Editor), child.Id, entity.Id, index, child.Name, child.Visible));
                SendSubtree(child, appeared);
            }
        }

        private void SendAssetPathsFor(ComponentInstance component)
        {
            if (_schema == null || _assetPaths == null)
            {
                return;
            }
            foreach (Property field in _schema.GetAllFields(component.Type))
            {
                SendAssetPathsIn(field.Type, component.Values.Field(field.Name), depth: 0);
            }
        }

        /// <summary>
        /// 値の中のアセット参照を全部送る。アセット参照であることは型自身(ZnTypeRef.ResourceTypeId)が知っている。
        /// 参照の配列(per-slot マテリアル等)は要素ごと、struct(埋め込みカーブの資産参照等)はスキーマのフィールドを辿る。
        /// </summary>
        private void SendAssetPathsIn(ZnTypeRef type, PropertyValue? value, int depth)
        {
            if (value == null || depth > 16)
            {
                return;
            }
            if (type.IsResourceRef)
            {
                SendAssetPath(value);
            }
            else if (type is { Kind: TypeKind.Array, Element: { } element } && value is ArrayValue array)
            {
                foreach (PropertyValue item in array.Items)
                {
                    SendAssetPathsIn(element, item, depth + 1);
                }
            }
            else if (type is { Kind: TypeKind.Struct, StructId: { } structId } && value is StructValue structValue
                && _schema!.FindStruct(structId) is { } schemaStruct)
            {
                foreach (Property field in schemaStruct.Fields)
                {
                    SendAssetPathsIn(field.Type, structValue.Field(field.Name), depth + 1);
                }
            }
        }

        private void SendAssetPath(PropertyValue? value)
        {
            if (value is not ScalarValue scalar
                || !AssetId.TryParse(scalar.AsString(), out AssetId id) || !id.IsValid)
            {
                return; // 参照なし
            }
            SendAssetPathById(id);
        }

        /// <summary>
        /// アセット保存の通知(ホットリロード)。dedupe を解除して RegisterAssetPath を再送する。
        /// resolver(cook-on-resolve)がソース更新を検知して再 cook し、ランタイムは同 Guid の再登録を
        /// 「変更」として扱い、ロード済みリソースの evict と結線の引き直しを行う。
        /// 未送信(=ランタイムが未参照)のアセットは何もしない。
        /// 保存したアセットを**cook の入力として読んだ**送信済みのアセット(例: 中間の親を保存したマテリアルインスタンス。
        /// ランタイムの参照には現れない)も作り直して送り直す(Docs/Design/MaterialInstance.md §4)。
        /// </summary>
        public void NotifyAssetSaved(AssetId id)
        {
            var resend = new List<AssetId>();
            if (_sentAssetPaths.Remove(id))
            {
                resend.Add(id);
            }
            if (_assetPaths != null)
            {
                foreach (AssetId dependent in _assetPaths.CookedDependentsOf(id))
                {
                    if (_sentAssetPaths.Remove(dependent))
                    {
                        resend.Add(dependent);
                    }
                }
            }
            foreach (AssetId target in resend)
            {
                SendAssetPathById(target);
            }
        }

        /// <summary>
        /// 任意アセット(+依存)のパス登録をランタイムへ保証する(メッシュプレビュー等のシーン外要求)。
        /// 依存優先(deps-first)・dedupe・非同期 cook はシーン同期と同じ既存キューに乗る。
        /// 非同期 cook の場合、登録の到着は呼び出しより遅れうる(受け側は再試行で拾う契約)。
        /// </summary>
        public void EnsureAssetPathRegistered(AssetId id) => SendAssetPathById(id);

        private void SendAssetPathById(AssetId id)
        {
            if (_assetPaths == null || _sentAssetPaths.Contains(id) || _pendingAssetPaths.Contains(id))
            {
                return; // resolver 未提供(テスト/ヘッドレス)/送信済み(dedupe)/解決中
            }

            // **deps-first(post-order)**: 被参照(テクスチャ等)のパスを必ず参照元(マテリアル)より先に
            // 送る。これにより「参照元ロード時点で依存は登録済み」が順序として保証され、ランタイムの
            // 後着 evict はホットリロード専用に戻る(バーストで同一フレームに詰まっても順序は不変)。

            // 同期経路: cook 不要(メッシュ等=索引引きのみ、または cook キャッシュ有効)は UI スレッドで
            // 即時解決して送る。テスト/ヘッドレス(_resolveContext null)も同経路。
            if (_resolveContext == null || !_assetPaths.RequiresCook(id))
            {
                // 再帰の循環は _pendingAssetPaths(冒頭の早期 return)で停止する。
                // dedupe 登録は「実際に解決して送れたもの」だけ(失敗を送信済み扱いにしない)。
                _pendingAssetPaths.Add(id);
                try
                {
                    if (_assetPaths.TryResolve(id, out string absolutePath, out IReadOnlyList<AssetId> dependencies))
                    {
                        foreach (AssetId dependency in dependencies)
                        {
                            SendAssetPathById(dependency); // 依存を先に
                        }
                        _bridge.Send(new RegisterAssetPathMsg(NextStamp(ChangeOrigin.Editor), id, absolutePath));
                        _sentAssetPaths.Add(id);
                    }
                }
                finally
                {
                    _pendingAssetPaths.Remove(id);
                }
                return;
            }

            // 非同期経路: cook-on-resolve を UI から外す。依存もバックグラウンドで解決し切ってから、
            // post-order(依存→自分)の一括リストを UI スレッドで順に送る。要求同士の並列度の上限は resolver の cook の枠
            // (待つ要求はスレッドも枠も持たない。EditorPerfMeasurement.md §11)。
            _pendingAssetPaths.Add(id);
            _asyncResolvesInFlight++;
            ReportCookQueued(); // ステータスバー: 「Cooking assets (done/total)」を進める
            ISyncAssetPathResolver resolver = _assetPaths;
            _ = Task.Run(async () =>
            {
                List<(AssetId Id, string Path)> ordered = await ResolveDepsFirstAsync(resolver, id).ConfigureAwait(false);
                _resolveContext.Post(state =>
                {
                    _pendingAssetPaths.Remove(id);
                    ReportCookDone();
                    try
                    {
                        if (_disposed)
                        {
                            return;
                        }
                        foreach ((AssetId assetId, string path) in ordered)
                        {
                            if (_sentAssetPaths.Add(assetId)) // 未送信のみ(dedupe は UI スレッドで判定)
                            {
                                _bridge.Send(new RegisterAssetPathMsg(NextStamp(ChangeOrigin.Editor), assetId, path));
                            }
                        }
                    }
                    finally
                    {
                        if (--_asyncResolvesInFlight == 0)
                        {
                            AssetResolvesSettled?.Invoke();
                        }
                    }
                }, null);
            });
        }

        // cook キューへ 1 件積まれた(UI スレッド)。実行数(total)を進め、初回はハンドルを開く。
        private void ReportCookQueued()
        {
            if (_progress == null)
            {
                return;
            }
            _cookQueued++;
            _cookProgress ??= _progress.Begin("Cooking assets");
            _cookProgress.Report("マテリアル/テクスチャを cook 中…", _cookDone, _cookQueued);
        }

        // cook が 1 件完了した(UI スレッド)。キューが枯れたらハンドルを閉じてバーを消す。
        private void ReportCookDone()
        {
            if (_progress == null || _cookProgress == null)
            {
                return;
            }
            _cookDone++;
            if (_cookDone >= _cookQueued)
            {
                _cookProgress.Dispose();
                _cookProgress = null;
                _cookQueued = 0;
                _cookDone = 0;
            }
            else
            {
                _cookProgress.Report("マテリアル/テクスチャを cook 中…", _cookDone, _cookQueued);
            }
        }

        /// <summary>同期版(テスト用)。<see cref="ResolveDepsFirstAsync"/> の完了を待つ。</summary>
        internal static List<(AssetId Id, string Path)> ResolveDepsFirst(ISyncAssetPathResolver resolver, AssetId root) =>
            ResolveDepsFirstAsync(resolver, root).GetAwaiter().GetResult();

        /// <summary>
        /// バックグラウンドで依存グラフを解決し、post-order(依存が先・自分が最後)に展開して返す。
        /// 解決は**ノードごとに独立して並列**: 自分の解決が終わった時点で子の解決を始める(波の区切りで最も遅い兄弟を待たない。
        /// 旧実装は深さごとの Parallel.ForEach で、1 個の遅いマテリアル cook が次の深さ全体を止めていた)。
        /// 各ノードは「最初に見つけた親」が始めて待つ(始めた子だけを待つ = 循環があっても待ち合いにならない)。
        /// 順序付けは発見したグラフを単一スレッドで DFS して作る = 並列の完了順に依存しない。
        /// 解決失敗は黙って除外(dedupe を汚さない=後で再試行できる)。循環は started が止める。
        /// </summary>
        internal static async Task<List<(AssetId Id, string Path)>> ResolveDepsFirstAsync(ISyncAssetPathResolver resolver, AssetId root)
        {
            // 1) 発見: 各ノードの解決をスレッドプールで始める(同期実装の resolver でも兄弟が並ぶように Task.Run)。
            var resolved = new System.Collections.Concurrent.ConcurrentDictionary<AssetId, (string Path, IReadOnlyList<AssetId> Deps)>();
            var started = new System.Collections.Concurrent.ConcurrentDictionary<AssetId, byte>();
            async Task Visit(AssetId id)
            {
                ResolvedAssetPath? result;
                try
                {
                    result = await Task.Run(() => resolver.ResolveAsync(id)).ConfigureAwait(false);
                }
                catch (Exception)
                {
                    result = null; // cook 失敗は未解決扱い
                }
                if (result == null)
                {
                    return;
                }
                resolved[id] = (result.AbsolutePath, result.Dependencies);
                var children = new List<Task>();
                foreach (AssetId dependency in result.Dependencies)
                {
                    if (started.TryAdd(dependency, 0))
                    {
                        children.Add(Visit(dependency));
                    }
                }
                await Task.WhenAll(children).ConfigureAwait(false);
            }
            started.TryAdd(root, 0);
            await Visit(root).ConfigureAwait(false);

            // 2) 順序付け: 発見グラフを DFS して post-order(依存 → 自分)。未解決ノードは葉として飛ばす。
            var ordered = new List<(AssetId Id, string Path)>(resolved.Count);
            var emitted = new HashSet<AssetId>();
            void Emit(AssetId id)
            {
                if (!emitted.Add(id) || !resolved.TryGetValue(id, out var entry))
                {
                    return;
                }
                foreach (AssetId dependency in entry.Deps)
                {
                    Emit(dependency);
                }
                ordered.Add((id, entry.Path));
            }
            Emit(root);
            return ordered;
        }

        // ===== ローカル編集 → 差分送信 =====
        private void OnLocalChanged(SceneChangeBatch batch)
        {
            // ループ防止の主役は per-change の origin(FromRemote)。remote(ランタイム)起点の適用は送り返さない。
            // グローバル flag(_applyingRemote)と違い per-batch なので、remote 適用中に起きた「ローカル発の副作用」
            // (別の ApplyLocalChange=FromRemote:false)は正しく転送される。
            if (_document is not { } document || batch.FromRemote)
            {
                return;
            }
            // Undo(逆適用)は送信方向を反転する: Create↔Destroy / Attach↔Detach。型だけで方向を決めると
            // Undo で「削除の再送」になり、エディタは復元されてもランタイムが復元されない。
            bool inverted = batch.Inverted;
            var appeared = new HashSet<Entity>(); // このバッチで(再)出現した個体(子孫を含む)
            foreach (ISceneChange change in batch.Changes)
            {
                // 削除の Undo で既に部分木ごと送った個体(同じバッチで親と子の両方が名指された場合)は重ねて送らない。
                if (change.Kind == SceneChangeKind.Deleted && inverted
                    && document.Index.TryGetEntity(change.Entity, out Entity alreadySent) && appeared.Contains(alreadySent))
                {
                    continue;
                }
                if (TranslateLocal(document, change, inverted) is { } message)
                {
                    _bridge.Send(message);
                }

                // エンティティが「出現する側」(新規 Spawn、または Delete の Undo=復活)なら全コンポーネントを随伴。
                bool entityAppears =
                    (change.Kind == SceneChangeKind.Created && !inverted) ||
                    (change.Kind == SceneChangeKind.Deleted && inverted);
                if (entityAppears)
                {
                    Entity appearedRoot = document.GetEntity(change.Entity);
                    if (change.Kind == SceneChangeKind.Deleted)
                    {
                        // 削除の Undo は**部分木ごと**戻るのに、変更が名指すのはルートだけ。子孫も送らないとランタイムに
                        // 再生成されない(EntityReference.md P2)。生成(Created)は個体ごとに変更が来るので従来どおり 1 体ずつ。
                        SendSubtree(appearedRoot, appeared);
                    }
                    else
                    {
                        appeared.Add(appearedRoot);
                        SendComponents(appearedRoot);
                        _bridge.Send(new EntityReadyMsg(NextStamp(ChangeOrigin.Editor), change.Entity));
                    }
                }
                else if (change is AddComponentChange add)
                {
                    // Add の適用=Attach、Undo=Detach。
                    if (inverted)
                    {
                        _bridge.Send(new DetachComponentMsg(
                            NextStamp(ChangeOrigin.Editor), change.Entity, add.Component.Type.Name, add.Component.Id.Value));
                    }
                    else
                    {
                        SendComponent(change.Entity, add.Component);
                    }
                }
                else if (change is RemoveComponentChange remove)
                {
                    // Remove の適用=Detach、Undo=Attach(復活)。
                    if (inverted)
                    {
                        SendComponent(change.Entity, remove.Component);
                    }
                    else
                    {
                        _bridge.Send(new DetachComponentMsg(
                            NextStamp(ChangeOrigin.Editor), change.Entity, remove.Component.Type.Name, remove.Component.Id.Value));
                    }
                }
                else if (change is SetComponentValuesChange values)
                {
                    // 値の置き換え。Attach はコンポーネント id キーの upsert(同じ id = 同じ個体の更新)なので、適用も Undo も
                    // 「今の値を full payload で送る」だけでよい(方向の反転が要らない状態ベースの変更)。
                    SendComponent(change.Entity, values.Component);
                }
            }
            if (appeared.Count != 0)
            {
                // 出現した個体を指していた参照を引き直させる(セッション id が変わっていても繋がる)。
                ResendReferrers(document, appeared);
                // 出現した個体同士の参照: 参照先が後ろに並んでいた分を拾う。
                foreach (Entity entity in appeared)
                {
                    foreach (ComponentInstance component in entity.Components)
                    {
                        if (HasObjectRefs(component.Type))
                        {
                            SendComponent(entity.Id, component);
                        }
                    }
                }
            }
        }

        private SceneSyncMessage? TranslateLocal(EntityDocument document, ISceneChange change, bool inverted)
        {
            ChangeStamp stamp = NextStamp(ChangeOrigin.Editor);
            switch (change.Kind)
            {
                case SceneChangeKind.Created:
                    // Create の適用=Spawn、Undo=Destroy(この時点でエンティティは document から外れている)。
                    if (inverted)
                    {
                        return new DestroyEntity(stamp, change.Entity);
                    }
                    else
                    {
                        Entity e = document.GetEntity(change.Entity);
                        return new SpawnEntity(stamp, e.Id, document.Index.ParentOf(e.Id), document.IndexInParent(e.Id), e.Name);
                    }
                case SceneChangeKind.Deleted:
                    // Delete の適用=Destroy、Undo=Spawn(この時点でエンティティは復元済み)。
                    if (inverted)
                    {
                        Entity e = document.GetEntity(change.Entity);
                        return new SpawnEntity(stamp, e.Id, document.Index.ParentOf(e.Id), document.IndexInParent(e.Id), e.Name);
                    }
                    return new DestroyEntity(stamp, change.Entity);
                case SceneChangeKind.Renamed:
                    // 状態ベース(現在名を送る)。Invert 済みなので反転不要。
                    return new RenameEntityMsg(stamp, change.Entity, document.GetEntity(change.Entity).Name);
                case SceneChangeKind.Reparented:
                {
                    // 状態ベース(現在の親/index を送る)。Invert 済みなので反転不要。
                    EntityId id = change.Entity;
                    return new ReparentEntityMsg(stamp, id, document.Index.ParentOf(id), document.IndexInParent(id));
                }
                case SceneChangeKind.VisibilityChanged:
                {
                    // 状態ベース(現在の永続フラグ+一時非表示を送る)。Invert 済みなので反転不要。
                    EntityId id = change.Entity;
                    return new SetEntityVisibilityMsg(stamp, id, document.GetEntity(id).Visible,
                        _visibility?.IsEditorHidden(id) ?? false);
                }
                default:
                    return null; // ComponentChanged 等は未対応(将来)
            }
        }

        // ===== Runtime 発の受信 → 取り込み =====
        // 契約(案1): ランタイムは **自分が起点にした変更(Runtime-origin)だけ**を送る。エディタ起点の変更を
        // echo し返さない。よってループ防止の主役は下の Origin==Runtime 判定(=Runtime 起点しか取り込まない)。
        private void OnReceived(SceneSyncMessage message)
        {
            // 副次の安全弁: 自分のセッションが出したものは無視(契約が守られていれば発生しない)。
            if (message.Stamp.SessionId == _sessionId)
            {
                return;
            }
            // 主役: Runtime 起点のみ取り込む。エディタ起点(echo)はここで弾かれる。
            if (message.Stamp.Origin != ChangeOrigin.Runtime || _document is not { } document)
            {
                return;
            }
            // Possess のみ編集モデルへ反映する。Edit は無視、Play は別 replica の preview(本モデルへは戻さない)。
            if (Mode != SceneSyncMode.Possess)
            {
                return;
            }
            if (ToChange(message) is not { } change)
            {
                return;
            }

            _applyingRemote = true;
            try
            {
                document.ApplyRemoteChange(change); // Undo に積まない / OnLocalChanged は guard で送り返さない
            }
            finally
            {
                _applyingRemote = false;
            }
        }

        private static ISceneChange? ToChange(SceneSyncMessage message) => message switch
        {
            SpawnEntity m => new CreateEntity(new Entity(m.Name) { Id = m.Id }, m.Parent, m.Index),
            DestroyEntity m => new DeleteEntity(m.Id),
            RenameEntityMsg m => new RenameEntity(m.Id, m.Name),
            ReparentEntityMsg m => new ReparentEntity(m.Id, m.Parent, m.Index),
            SetEntityVisibilityMsg m => new SetEntityVisible(m.Id, m.Visible), // 一時非表示はランタイム発では扱わない
            _ => null, // Begin/End は制御フレーム
        };

        public void Dispose()
        {
            _disposed = true; // 進行中の非同期解決の完了コールバックを無効化する
            _bridge.Received -= OnReceived;
            if (_visibility != null)
            {
                _visibility.EditorHiddenChanged -= OnEditorHiddenChanged;
            }
            if (_levelSettings != null)
            {
                _levelSettings.Changed -= OnLevelSettingsChanged;
            }
            if (_gameSettings != null)
            {
                _gameSettings.Changed -= OnGameSettingsChanged;
            }
            if (_document != null)
            {
                _document.Changed -= OnLocalChanged;
            }
        }
    }
}
