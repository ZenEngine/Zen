using System.Collections.Generic;
using ZenEditor.Reflection;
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

        public void Apply(EntityDocument doc)
        {
            doc.GetEntity(_owner).AddComponent(_component);
            doc.Index.AddComponent(_owner, _component);
        }

        public void Invert(EntityDocument doc)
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

        public void Apply(EntityDocument doc)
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

        public void Invert(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_owner);
            int at = System.Math.Clamp(_index, 0, entity.Components.Count);
            entity.Components.Insert(at, _component);
            doc.Index.AddComponent(_owner, _component);
        }
    }

    /// <summary>
    /// コンポーネントの**値**を丸ごと置き換える変更コマンド。
    ///
    /// <para>
    /// 値の変更はすべてこれを通る: 詳細パネル(<see cref="ComponentPropertyTarget"/> の持ち主が確定)・ギズモ・テンプレート更新の伝播・
    /// 外からの操作。購読側(表示・ランタイム同期・Prefab の上書き記録)はこの変更の通知だけで追従する
    /// (Docs/Design/SceneEditModel.md)。
    /// </para>
    ///
    /// <para>
    /// <b>aliasing に注意</b>: <see cref="ComponentInstance.Values"/> は mutable で詳細パネルが直接書き換える。
    /// 参照を握ると undo/redo の旧値・新値が同じオブジェクトグラフを指して壊れるので、**新値も旧値も deep clone**
    /// して保持する。<see cref="ComponentInstance.Values"/> は差し替えできない(get-only)ので、適用は代入ではなく
    /// **中身の置換**(Fields をクリアして複製を投入)で行う。
    /// </para>
    /// </summary>
    public sealed class SetComponentValuesChange : ISceneChange
    {
        private readonly EntityId _owner;
        private readonly ComponentInstance _component;
        private readonly StructValue _newValues;
        private StructValue? _oldValues;

        public SetComponentValuesChange(EntityId owner, ComponentInstance component, StructValue newValues)
        {
            _owner = owner;
            _component = component;
            _newValues = (StructValue)newValues.Clone(); // 呼び出し側が後で書き換えても影響を受けない
        }

        public string Label => "Set Component Values";
        public SceneChangeKind Kind => SceneChangeKind.ComponentChanged;
        public EntityId Entity => _owner;

        /// <summary>値を変えたコンポーネント(SceneSync がランタイムへ再送するために公開)。</summary>
        public ComponentInstance Component => _component;

        public void Apply(EntityDocument doc)
        {
            _oldValues ??= (StructValue)_component.Values.Clone(); // 初回適用で旧状態を捕捉(Invert 用)
            Replace(_component.Values, _newValues);
        }

        public void Invert(EntityDocument doc) => Replace(_component.Values, _oldValues!);

        /// <summary>
        /// 適用済みの 2 つ(同じコンポーネントで、こちらの新値 = 後の旧値)を「こちらの旧値 → 後の新値」の 1 つにまとめる。
        /// ライブ編集(スクラブ)で連続した確定を 1 つの Undo にするため。続いていなければ null。
        /// </summary>
        internal SetComponentValuesChange? MergeWith(SetComponentValuesChange newer)
        {
            if (!ReferenceEquals(_component, newer._component) || _owner != newer._owner
                || _oldValues == null || newer._oldValues == null
                || !PropertyValueComparer.Equal(_newValues, newer._oldValues))
            {
                return null;
            }
            return new SetComponentValuesChange(_owner, _component, newer._newValues) { _oldValues = (StructValue)_oldValues.Clone() };
        }

        /// <summary>旧値と新値が同じ(A → B → A と戻した)= 何も変えていない。</summary>
        internal bool IsNoOp => _oldValues != null && PropertyValueComparer.Equal(_oldValues, _newValues);

        // Values は get-only なので、インスタンスを差し替えず中身を入れ替える
        // (詳細パネルが握っている StructValue 参照を生かしたまま値だけ変わる)。
        private static void Replace(StructValue target, StructValue source)
        {
            target.Fields.Clear();
            foreach (KeyValuePair<string, PropertyValue> field in source.Fields)
            {
                target.Fields[field.Key] = field.Value.Clone();
            }
        }
    }

    /// <summary>
    /// 事前構築したエンティティ(id・コンポーネント込み)を parent(None=ルート)の index 位置へ挿入する。
    /// id 採番は呼び出し側(EntityDocument.Allocate*)。redo でも同一参照を使い回すので id/参照は安定。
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

        public void Apply(EntityDocument doc) => doc.LinkEntity(_entity, _parent, _index);

        public void Invert(EntityDocument doc) => doc.UnlinkEntity(_entity);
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

        public void Apply(EntityDocument doc)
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

        public void Invert(EntityDocument doc) => doc.LinkEntity(_entity!, _parent, _index);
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

        public void Apply(EntityDocument doc)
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

        public void Invert(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            entity.Name = _oldName;
            entity.Revision++;
        }
    }

    /// <summary>永続の可視フラグ(<see cref="Entity.Visible"/>)を変更する(Undo 可)。</summary>
    public sealed class SetEntityVisible : ISceneChange
    {
        private readonly EntityId _id;
        private readonly bool _visible;
        private bool _captured;
        private bool _oldVisible = true;

        public SetEntityVisible(EntityId id, bool visible)
        {
            _id = id;
            _visible = visible;
        }

        public string Label => _visible ? "Show Entity" : "Hide Entity";
        public SceneChangeKind Kind => SceneChangeKind.VisibilityChanged;
        public EntityId Entity => _id;
        public bool Visible => _visible;

        public void Apply(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            if (!_captured)
            {
                _oldVisible = entity.Visible;
                _captured = true;
            }
            entity.Visible = _visible;
            entity.Revision++;
        }

        public void Invert(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            entity.Visible = _oldVisible;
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
        private string _oldFolder = string.Empty;

        public ReparentEntity(EntityId id, EntityId newParent, int newIndex)
        {
            _id = id;
            _newParent = newParent;
            _newIndex = newIndex;
        }

        public string Label => "Reparent Entity";
        public SceneChangeKind Kind => SceneChangeKind.Reparented;
        public EntityId Entity => _id;

        /// <summary>付け替え先の親(None = ルート)。</summary>
        public EntityId NewParent => _newParent;

        /// <summary>付け替え先での位置。</summary>
        public int NewIndex => _newIndex;

        public void Apply(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            if (!_captured)
            {
                _oldParent = doc.Index.ParentOf(_id);
                _oldIndex = doc.IndexInParent(_id);
                _oldFolder = entity.FolderPath;
                _captured = true;
            }
            doc.MoveEntity(entity, _newParent, _newIndex);
            // フォルダは親(持ち主)の中のパス = 親が変われば外す(古い持ち主のパスを新しい持ち主へ持ち込まない)。
            // 新しい持ち主のフォルダへ入れるなら、この後に SetEntityFolder を積む。
            if (_oldParent != _newParent)
            {
                entity.FolderPath = string.Empty;
            }
            entity.Revision++;
        }

        public void Invert(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            doc.MoveEntity(entity, _oldParent, _oldIndex);
            entity.FolderPath = _oldFolder;
            entity.Revision++;
        }
    }
}
