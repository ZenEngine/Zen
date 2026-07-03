using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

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
        private readonly Guid _sessionId = Guid.NewGuid();
        private ulong _sequence;
        private LevelDocument? _document;
        private bool _applyingRemote; // 受信適用中は送り返さない(echo 防止)

        public SceneSyncService(ISceneSyncBridge bridge)
        {
            _bridge = bridge;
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
            foreach (Entity child in entity.Children)
            {
                SendSpawnRecursive(document, child, entity.Id);
            }
        }

        // ===== ローカル編集 → 差分送信 =====
        private void OnLocalChanged(SceneChangeBatch batch)
        {
            if (_applyingRemote || _document is not { } document)
            {
                return; // Runtime 発の適用中は送り返さない
            }
            foreach (ISceneChange change in batch.Changes)
            {
                if (TranslateLocal(document, change) is { } message)
                {
                    _bridge.Send(message);
                }
            }
        }

        private SceneSyncMessage? TranslateLocal(LevelDocument document, ISceneChange change)
        {
            ChangeStamp stamp = NextStamp(ChangeOrigin.Editor);
            switch (change.Kind)
            {
                case SceneChangeKind.Created:
                {
                    Entity e = document.GetEntity(change.Entity);
                    return new SpawnEntity(stamp, e.Id, document.Index.ParentOf(e.Id), document.IndexInParent(e.Id), e.Name);
                }
                case SceneChangeKind.Deleted:
                    return new DestroyEntity(stamp, change.Entity); // 既に外れている。id だけ送る
                case SceneChangeKind.Renamed:
                    return new RenameEntityMsg(stamp, change.Entity, document.GetEntity(change.Entity).Name);
                case SceneChangeKind.Reparented:
                {
                    EntityId id = change.Entity;
                    return new ReparentEntityMsg(stamp, id, document.Index.ParentOf(id), document.IndexInParent(id));
                }
                default:
                    return null; // ComponentChanged 等は未対応(将来)
            }
        }

        // ===== Runtime 発の受信 → 取り込み =====
        private void OnReceived(SceneSyncMessage message)
        {
            if (message.Stamp.SessionId == _sessionId)
            {
                return; // 自分が出したコマンドの echo
            }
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
