using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Sync
{
    /// <summary>
    /// LevelDocument ⇄ Runtime replica の同期境界(Level スケール)。EntityId を越境キーにし、編集を差分コマンドで
    /// 送り、Runtime 発の変更を <see cref="LevelDocument.ApplyRemoteChange"/> で取り込む。echo は <see cref="ChangeStamp"/>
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
        private LevelDocument? _document;
        // ループ防止の主役は per-change の origin(SceneChangeBatch.FromRemote)。これは主役から降格した
        // **再入ガードの最終安全弁**で、remote 適用中に ResyncEntityComponents 等が走らないようにするだけ。
        private bool _applyingRemote;

        public SceneSyncService(ISceneSyncBridge bridge, TypeRegistry? schema = null, ISyncAssetPathResolver? assetPaths = null)
        {
            _bridge = bridge;
            _schema = schema;
            _assetPaths = assetPaths;
            _bridge.Received += OnReceived;
        }

        /// <summary>同期方向のモード(既定 Edit = Runtime 発を受けない)。</summary>
        public SceneSyncMode Mode { get; set; } = SceneSyncMode.Edit;

        /// <summary>このエディタセッションの ID(自分のコマンドの echo 判定に使う)。</summary>
        public Guid SessionId => _sessionId;

        /// <summary>ドキュメントを同期対象にし、初期スナップショットを送る。</summary>
        public void Attach(LevelDocument document)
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
        public void SendSnapshot(LevelDocument document)
        {
            // フルスナップショットは全状態の再送。asset path の dedupe もリセットし、RegisterAssetPath を
            // 確実に再送する。これをしないと「接続前に開く/ランタイム再起動」で RegisterAssetPath だけ取りこぼされ、
            // ランタイムが mesh の Guid→パスを知れず解決に失敗する(無音で描画されない)。
            _sentAssetPaths.Clear();
            _bridge.Send(new BeginLoadLevel(NextStamp(ChangeOrigin.Editor), document.AssetId));
            foreach (Entity root in document.Asset.Entities)
            {
                SendSpawnRecursive(document, root, EntityId.None);
            }
            _bridge.Send(new EndLoadLevel(NextStamp(ChangeOrigin.Editor)));
        }

        private void SendSpawnRecursive(LevelDocument document, Entity entity, EntityId parent)
        {
            int index = document.SiblingList(parent).IndexOf(entity);
            _bridge.Send(new SpawnEntity(NextStamp(ChangeOrigin.Editor), entity.Id, parent, index, entity.Name));
            SendComponents(entity);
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

        // ===== コンポーネント随伴(Spawn 直後/追加時)。fields は ZTBS(名前キー)でランタイム reflection が適用 =====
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
            byte[] fields = StructValueTaggedCodec.Encode(component.Type, component.Values, _schema);
            _bridge.Send(new AttachComponentMsg(NextStamp(ChangeOrigin.Editor), owner, component.Type.Name, fields));
        }

        private void SendAssetPathsFor(ComponentInstance component)
        {
            if (_schema == null || _assetPaths == null)
            {
                return;
            }
            foreach (Property field in _schema.GetAllFields(component.Type))
            {
                // アセット参照であることは型自身(ZnTypeRef.ResourceTypeId)が知っている。
                if (field.Type.IsResourceRef)
                {
                    SendAssetPath(component.Values.Field(field.Name));
                }
                else if (field.Type is { Kind: TypeKind.Array, Element.IsResourceRef: true }
                    && component.Values.Field(field.Name) is ArrayValue array)
                {
                    // 参照の配列(per-slot マテリアル等)は要素ごとに送る。
                    foreach (PropertyValue item in array.Items)
                    {
                        SendAssetPath(item);
                    }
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
        /// </summary>
        public void NotifyAssetSaved(AssetId id)
        {
            if (_sentAssetPaths.Remove(id))
            {
                SendAssetPathById(id);
            }
        }

        private void SendAssetPathById(AssetId id)
        {
            if (_assetPaths == null || _sentAssetPaths.Contains(id))
            {
                return; // resolver 未提供(テスト/ヘッドレス)/送信済み(dedupe)
            }
            // dedupe 登録は「実際に解決して送れたもの」だけに行う。解決失敗(レジストリ未整備等)で先に
            // 送信済み扱いにすると、後で解決可能になっても二度と送られなくなる。
            if (_assetPaths.TryResolve(id, out string absolutePath, out IReadOnlyList<AssetId> dependencies))
            {
                _bridge.Send(new RegisterAssetPathMsg(NextStamp(ChangeOrigin.Editor), id, absolutePath));
                _sentAssetPaths.Add(id);
                // cooked が参照する他アセット(material→albedo テクスチャ等)も登録する。
                // 再帰は dedupe(_sentAssetPaths)で必ず停止する。
                foreach (AssetId dependency in dependencies)
                {
                    SendAssetPathById(dependency);
                }
            }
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
            foreach (ISceneChange change in batch.Changes)
            {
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
                    SendComponents(document.GetEntity(change.Entity));
                }
                else if (change is AddComponentChange add)
                {
                    // Add の適用=Attach、Undo=Detach。
                    if (inverted)
                    {
                        _bridge.Send(new DetachComponentMsg(
                            NextStamp(ChangeOrigin.Editor), change.Entity, add.Component.Type.Name));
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
                            NextStamp(ChangeOrigin.Editor), change.Entity, remove.Component.Type.Name));
                    }
                }
            }
        }

        private SceneSyncMessage? TranslateLocal(LevelDocument document, ISceneChange change, bool inverted)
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
            _ => null, // Begin/End は制御フレーム
        };

        public void Dispose()
        {
            _bridge.Received -= OnReceived;
            if (_document != null)
            {
                _document.Changed -= OnLocalChanged;
            }
        }
    }
}
