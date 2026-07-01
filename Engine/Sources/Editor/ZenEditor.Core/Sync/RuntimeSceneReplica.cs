using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Core.Sync
{
    /// <summary>replica 上の 1 エンティティ(編集モデルの軽量コピー)。</summary>
    public sealed class ReplicaEntity
    {
        public EntityId Id { get; init; }
        public string Name { get; set; } = string.Empty;
        public EntityId Parent { get; set; }
        public List<EntityId> Children { get; } = new();
    }

    /// <summary>
    /// 同期の「Runtime 側」参照実装。<see cref="ISceneSyncBridge"/> から差分/スナップショットを受けて
    /// Entity replica(<see cref="EntityId"/> で対応付け)を保持する。ロード中(Begin..End)は live 更新を抑制し、
    /// EndLoadLevel で確定する(描画/スクリプトの代わり)。Runtime 起点の編集は Origin=Runtime + 自セッションの
    /// stamp で送り返す。
    ///
    /// 実 Runtime は C++(Zen-Entry)だが、gRPC/受信側は未実装。本クラスは C# の参照 replica
    /// (in-process プレビュー + ループバック検証)であり、同期プロトコルの「相手側」を具体化する。
    /// </summary>
    public sealed class RuntimeSceneReplica : IDisposable
    {
        private readonly ISceneSyncBridge _bridge;
        private readonly Guid _sessionId = Guid.NewGuid();
        private ulong _sequence;
        private ulong _runtimeIdCounter;

        private readonly Dictionary<EntityId, ReplicaEntity> _entities = new();
        private readonly List<EntityId> _roots = new();

        public RuntimeSceneReplica(ISceneSyncBridge bridge)
        {
            _bridge = bridge;
            _bridge.Received += OnReceived;
        }

        /// <summary>ロード(Begin..End)中。live 更新(描画/スクリプト相当)は抑制する。</summary>
        public bool IsLoading { get; private set; }

        public int Count => _entities.Count;
        public IReadOnlyList<EntityId> Roots => _roots;
        public bool TryGet(EntityId id, out ReplicaEntity entity) => _entities.TryGetValue(id, out entity!);

        // ===== 受信(Editor → Runtime) =====
        private void OnReceived(SceneSyncMessage message)
        {
            switch (message)
            {
                case BeginLoadLevel:
                    IsLoading = true;
                    Clear();
                    break;
                case EndLoadLevel:
                    IsLoading = false; // ここで確定(描画/スクリプト再開に相当)
                    break;
                case SpawnEntity s:
                    ApplySpawn(s.Id, s.Parent, s.Index, s.Name);
                    break;
                case DestroyEntity d:
                    ApplyDestroy(d.Id);
                    break;
                case RenameEntityMsg r:
                    if (_entities.TryGetValue(r.Id, out ReplicaEntity? re))
                    {
                        re.Name = r.Name;
                    }
                    break;
                case ReparentEntityMsg rp:
                    ApplyReparent(rp.Id, rp.Parent, rp.Index);
                    break;
            }
        }

        // ===== Runtime 起点の編集(物理/スクリプト/憑依 操作の代理)。replica を更新し相手へ送る =====

        /// <summary>Runtime 側で新規エンティティを生成する(Runtime レンジ id を採番)。</summary>
        public EntityId RuntimeSpawn(EntityId parent, int index, string name)
        {
            var id = new EntityId(EntityId.RuntimeRangeStart | ++_runtimeIdCounter);
            ApplySpawn(id, parent, index, name);
            _bridge.Send(new SpawnEntity(NextStamp(), id, parent, index, name));
            return id;
        }

        /// <summary>Runtime 側で改名する(Possess 中なら Editor 側モデルへ反映される)。</summary>
        public void RuntimeRename(EntityId id, string name)
        {
            if (_entities.TryGetValue(id, out ReplicaEntity? e))
            {
                e.Name = name;
            }
            _bridge.Send(new RenameEntityMsg(NextStamp(), id, name));
        }

        private ChangeStamp NextStamp() => new(_sessionId, ++_sequence, ChangeOrigin.Runtime);

        // ===== replica 状態の更新 =====
        private void Clear()
        {
            _entities.Clear();
            _roots.Clear();
        }

        private void ApplySpawn(EntityId id, EntityId parent, int index, string name)
        {
            var entity = new ReplicaEntity { Id = id, Name = name, Parent = parent };
            _entities[id] = entity;
            List<EntityId> siblings = SiblingList(parent);
            siblings.Insert(Math.Clamp(index, 0, siblings.Count), id);
        }

        private void ApplyDestroy(EntityId id)
        {
            if (!_entities.TryGetValue(id, out ReplicaEntity? entity))
            {
                return;
            }
            foreach (EntityId child in new List<EntityId>(entity.Children))
            {
                ApplyDestroy(child);
            }
            SiblingList(entity.Parent).Remove(id);
            _entities.Remove(id);
        }

        private void ApplyReparent(EntityId id, EntityId newParent, int index)
        {
            if (!_entities.TryGetValue(id, out ReplicaEntity? entity))
            {
                return;
            }
            SiblingList(entity.Parent).Remove(id);
            entity.Parent = newParent;
            List<EntityId> target = SiblingList(newParent);
            target.Insert(Math.Clamp(index, 0, target.Count), id);
        }

        private List<EntityId> SiblingList(EntityId parent) =>
            parent.IsValid && _entities.TryGetValue(parent, out ReplicaEntity? p) ? p.Children : _roots;

        public void Dispose() => _bridge.Received -= OnReceived;
    }
}
