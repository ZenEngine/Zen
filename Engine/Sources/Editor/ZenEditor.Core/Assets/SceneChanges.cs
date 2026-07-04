using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>エンティティへコンポーネントを追加する(フラット)。id は呼び出し側が採番して component に設定済みであること。</summary>
    public sealed class AddComponentChange : ISceneChange
    {
        private readonly EntityId _owner;
        private readonly ComponentInstance _component;

        public AddComponentChange(EntityId owner, ComponentInstance component)
        {
            _owner = owner;
            _component = component;
        }

        public string Label => "Add Component";
        public SceneChangeKind Kind => SceneChangeKind.ComponentChanged;
        public EntityId Entity => _owner;

        /// <summary>追加したコンポーネント(SceneSync がランタイムへ随伴送信するために公開)。</summary>
        public ComponentInstance Component => _component;

        public void Apply(LevelDocument doc)
        {
            doc.GetEntity(_owner).AddComponent(_component);
            doc.Index.AddComponent(_owner, _component);
        }

        public void Invert(LevelDocument doc)
        {
            doc.GetEntity(_owner).RemoveComponent(_component);
            doc.Index.RemoveComponent(_component.Id);
        }
    }

    /// <summary>エンティティからコンポーネントを取り除く。redo でも同一参照を使い回すので undo で元位置へ戻せる。</summary>
    public sealed class RemoveComponentChange : ISceneChange
    {
        private readonly EntityId _owner;
        private readonly ComponentInstance _component;
        private bool _captured;
        private int _index;

        public RemoveComponentChange(EntityId owner, ComponentInstance component)
        {
            _owner = owner;
            _component = component;
        }

        public string Label => "Remove Component";
        public SceneChangeKind Kind => SceneChangeKind.ComponentChanged;
        public EntityId Entity => _owner;

        /// <summary>取り除いたコンポーネント(SceneSync がランタイムへ Detach 送信するために公開)。</summary>
        public ComponentInstance Component => _component;

        public void Apply(LevelDocument doc)
        {
            Entity entity = doc.GetEntity(_owner);
            if (!_captured)
            {
                _index = entity.Components.IndexOf(_component);
                _captured = true;
            }
            entity.RemoveComponent(_component);
            doc.Index.RemoveComponent(_component.Id);
        }

        public void Invert(LevelDocument doc)
        {
            Entity entity = doc.GetEntity(_owner);
            int at = System.Math.Clamp(_index, 0, entity.Components.Count);
            entity.Components.Insert(at, _component);
            doc.Index.AddComponent(_owner, _component);
        }
    }

    /// <summary>
    /// 事前構築したエンティティ(id・コンポーネント込み)を parent(None=ルート)の index 位置へ挿入する。
    /// id 採番は呼び出し側(LevelDocument.Allocate*)。redo でも同一参照を使い回すので id/参照は安定。
    /// </summary>
    public sealed class CreateEntity : ISceneChange
    {
        private readonly Entity _entity;
        private readonly EntityId _parent;
        private readonly int _index;

        public CreateEntity(Entity entity, EntityId parent, int index)
        {
            _entity = entity;
            _parent = parent;
            _index = index;
        }

        /// <summary>名前だけの素のエンティティを作る簡易版(テスト/コンポーネント無し作成用)。</summary>
        public CreateEntity(EntityId id, EntityId parent, int index, string name)
            : this(new Entity(name) { Id = id }, parent, index)
        {
        }

        public string Label => "Create Entity";
        public SceneChangeKind Kind => SceneChangeKind.Created;
        public EntityId Entity => _entity.Id;

        public void Apply(LevelDocument doc) => doc.LinkEntity(_entity, _parent, _index);

        public void Invert(LevelDocument doc) => doc.UnlinkEntity(_entity);
    }

    /// <summary>エンティティ(と子孫)を削除する。逆変換用に削除前の位置と実体を捕捉する。</summary>
    public sealed class DeleteEntity : ISceneChange
    {
        private readonly EntityId _id;
        private bool _captured;
        private Entity? _entity;
        private EntityId _parent;
        private int _index;

        public DeleteEntity(EntityId id) => _id = id;

        public string Label => "Delete Entity";
        public SceneChangeKind Kind => SceneChangeKind.Deleted;
        public EntityId Entity => _id;

        public void Apply(LevelDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            if (!_captured)
            {
                _entity = entity;
                _parent = doc.Index.ParentOf(_id);
                _index = doc.IndexInParent(_id);
                _captured = true;
            }
            doc.UnlinkEntity(entity);
        }

        public void Invert(LevelDocument doc) => doc.LinkEntity(_entity!, _parent, _index);
    }

    /// <summary>エンティティ名を変更する。</summary>
    public sealed class RenameEntity : ISceneChange
    {
        private readonly EntityId _id;
        private readonly string _newName;
        private bool _captured;
        private string _oldName = string.Empty;

        public RenameEntity(EntityId id, string newName)
        {
            _id = id;
            _newName = newName;
        }

        public string Label => "Rename Entity";
        public SceneChangeKind Kind => SceneChangeKind.Renamed;
        public EntityId Entity => _id;

        public void Apply(LevelDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            if (!_captured)
            {
                _oldName = entity.Name;
                _captured = true;
            }
            entity.Name = _newName;
            entity.Revision++;
        }

        public void Invert(LevelDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            entity.Name = _oldName;
            entity.Revision++;
        }
    }

    /// <summary>エンティティを newParent(None=ルート)の index 位置へ付け替える。逆変換用に元の位置を捕捉する。</summary>
    public sealed class ReparentEntity : ISceneChange
    {
        private readonly EntityId _id;
        private readonly EntityId _newParent;
        private readonly int _newIndex;
        private bool _captured;
        private EntityId _oldParent;
        private int _oldIndex;

        public ReparentEntity(EntityId id, EntityId newParent, int newIndex)
        {
            _id = id;
            _newParent = newParent;
            _newIndex = newIndex;
        }

        public string Label => "Reparent Entity";
        public SceneChangeKind Kind => SceneChangeKind.Reparented;
        public EntityId Entity => _id;

        public void Apply(LevelDocument doc)
        {
            if (!_captured)
            {
                _oldParent = doc.Index.ParentOf(_id);
                _oldIndex = doc.IndexInParent(_id);
                _captured = true;
            }
            Entity entity = doc.GetEntity(_id);
            doc.MoveEntity(entity, _newParent, _newIndex);
            entity.Revision++;
        }

        public void Invert(LevelDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            doc.MoveEntity(entity, _oldParent, _oldIndex);
            entity.Revision++;
        }
    }
}
