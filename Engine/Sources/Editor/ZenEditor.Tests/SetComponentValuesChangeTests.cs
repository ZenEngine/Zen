using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// コンポーネント値の変更コマンド。これが無いと「値だけの変更」がどの <see cref="ISceneChange"/> にも
    /// 当たらず、ランタイムへ何も飛ばない(テンプレート更新の伝播で最初に踏む穴)。
    /// </summary>
    public sealed class SetComponentValuesChangeTests
    {
        private static TypeRegistry BuildSchema()
        {
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                Fields = new[] { new Property { Name = "_name", Type = ZnTypeRef.String } },
            };
            return new TypeRegistry("test", new ZnType[] { transform });
        }

        private static (EntityDocument doc, UndoRedoHistory undo, ComponentInstance component, EntityId owner) Setup()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var undo = new UndoRedoHistory();
            var asset = new LevelAsset { Name = "L" };
            asset.BindSchema(schema);
            var doc = new EntityDocument(asset, undo);

            EntityId owner = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(owner, EntityId.None, 0, "e"));
            ComponentInstance component = factory.CreateComponent("TransformComponent")!;
            component.Id = doc.AllocateComponentId();
            component.Values.Fields["_name"] = new ScalarValue("before");
            doc.ApplyLocalChange(new AddComponentChange(owner, component));
            return (doc, undo, component, owner);
        }

        [Fact]
        public void Apply_ReplacesValues_AndUndoRestoresThem()
        {
            (EntityDocument doc, UndoRedoHistory undo, ComponentInstance component, EntityId owner) = Setup();

            var next = new StructValue();
            next.Fields["_name"] = new ScalarValue("after");
            doc.ApplyLocalChange(new SetComponentValuesChange(owner, component, next));

            Assert.Equal("after", ((ScalarValue)component.Values.Field("_name")!).AsString());

            undo.Undo();
            Assert.Equal("before", ((ScalarValue)component.Values.Field("_name")!).AsString());

            undo.Redo();
            Assert.Equal("after", ((ScalarValue)component.Values.Field("_name")!).AsString());
        }

        [Fact]
        public void Apply_DoesNotAliasCallerValues()
        {
            (EntityDocument doc, _, ComponentInstance component, EntityId owner) = Setup();

            var next = new StructValue();
            next.Fields["_name"] = new ScalarValue("after");
            doc.ApplyLocalChange(new SetComponentValuesChange(owner, component, next));

            // 呼び出し側の StructValue を後から書き換えても、適用済みの値は影響を受けない
            // (握った参照を共有すると undo/redo の旧値・新値が同じグラフを指して壊れる)。
            ((ScalarValue)next.Fields["_name"]).Boxed = "mutated";
            Assert.Equal("after", ((ScalarValue)component.Values.Field("_name")!).AsString());
        }

        [Fact]
        public void Apply_KeepsComponentValuesInstance()
        {
            (EntityDocument doc, _, ComponentInstance component, EntityId owner) = Setup();
            StructValue held = component.Values; // 詳細パネルが握っている参照に相当

            var next = new StructValue();
            next.Fields["_name"] = new ScalarValue("after");
            doc.ApplyLocalChange(new SetComponentValuesChange(owner, component, next));

            // Values は get-only。差し替えではなく中身の置換なので、握っている参照から新値が見える。
            Assert.Same(held, component.Values);
            Assert.Equal("after", ((ScalarValue)held.Field("_name")!).AsString());
        }

        [Fact]
        public void ApplyDerivedChanges_IsOneBatch_NoUndo_NoDirty()
        {
            (EntityDocument doc, UndoRedoHistory undo, ComponentInstance component, EntityId owner) = Setup();
            doc.ClearDirty();
            uint revisionBefore = doc.Revision;
            int undoCountBefore = undo.History.Count;

            SceneChangeBatch? seen = null;
            doc.Changed += batch => seen = batch;

            var next = new StructValue();
            next.Fields["_name"] = new ScalarValue("propagated");
            EntityId added = doc.AllocateEntityId();
            doc.ApplyDerivedChanges(new ISceneChange[]
            {
                new CreateEntity(added, EntityId.None, 1, "fromTemplate"),
                new SetComponentValuesChange(owner, component, next),
            });

            // 1 バッチ・Revision は +1 のみ。
            Assert.NotNull(seen);
            Assert.Equal(2, seen!.Changes.Count);
            Assert.True(seen.FromDerived);
            Assert.Equal(revisionBefore + 1, doc.Revision);

            // 適用はされている。
            Assert.Equal("propagated", ((ScalarValue)component.Values.Field("_name")!).AsString());
            Assert.True(doc.Index.TryGetEntity(added, out _));

            // ユーザー操作ではないので Undo に積まれず、保存内容も変わっていないので dirty にもならない。
            Assert.Equal(undoCountBefore, undo.History.Count);
            Assert.False(doc.IsDirty);
        }
    }
}
