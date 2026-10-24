using System;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.UITests
{
    /// <summary>
    /// オブジェクト参照プロパティ(C++ の <c>EntityHandle</c> / <c>TComponentHandle&lt;T&gt;</c>)の編集子。
    /// 生の identity 文字列の TextBox ではなくピッカー(Button)として出ること、値の解決結果
    /// (相手の名前 / None / Missing)が表示されること、**Missing でも値を書き換えない**ことを確認する。
    /// </summary>
    public sealed class SceneObjectRefEditorTests
    {
        private static TypeRegistry BuildSchema()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var door = new ZnClass { Id = "DoorComponent", Name = "DoorComponent", BaseId = "EntityComponent", Fields = Array.Empty<Property>() };
            return new TypeRegistry("test", new ZnType[] { component, door });
        }

        private sealed class Fixture
        {
            public Fixture()
            {
                Registry = BuildSchema();
                var factory = new EntityFactory(Registry);
                var level = new LevelAsset { Name = "L" };
                level.BindSchema(Registry);
                var doorEntity = new Entity("Door") { Id = new EntityId(3) };
                ComponentInstance door = factory.CreateComponent("DoorComponent")!;
                door.Id = new ComponentId(30);
                doorEntity.AddComponent(door);
                level.Entities.Add(doorEntity);

                Undo = new UndoRedoHistory();
                Document = new EntityDocument(level, Undo);
            }

            public TypeRegistry Registry { get; }
            public UndoRedoHistory Undo { get; }
            public EntityDocument Document { get; }

            public (PropertyHandle Handle, Func<string> Read) MakeHandle(ZnTypeRef type, string initial)
            {
                PropertyValue value = new ScalarValue(initial);
                var desc = new Property { Name = "_target", Type = type };
                var slot = new PropertyValueSlot(() => value, v => value = v);
                var handle = new PropertyHandle(Registry, desc, new IValueSlot[] { slot }, Undo);
                return (handle, () => ((ScalarValue)value).AsString());
            }
        }

        private static string LabelOf(Control editor) =>
            ((TextBlock)((Button)editor).Content!).Text ?? string.Empty;

        [AvaloniaFact]
        public void ComponentRef_RendersAsPicker_AndShowsResolvedTarget()
        {
            var fixture = new Fixture();
            Assert.Same(fixture.Document, EntityDocument.FindForUndo(fixture.Undo)); // 「どのドキュメントか」は Undo 履歴から引ける

            (PropertyHandle handle, _) = fixture.MakeHandle(ZnTypeRef.ComponentRef("DoorComponent"), "#30");
            Control? editor = new SceneObjectRefPropertyEditor(scenes: null).Create(handle);

            Assert.IsType<Button>(editor); // 生テキストの入力欄ではない
            Assert.Equal("Door (DoorComponent)", LabelOf(editor!));
        }

        [AvaloniaFact]
        public void EmptyIsNone_AndMissingKeepsTheValue()
        {
            var fixture = new Fixture();

            (PropertyHandle none, _) = fixture.MakeHandle(ZnTypeRef.EntityRef, string.Empty);
            Assert.Equal("None", LabelOf(new SceneObjectRefPropertyEditor(null).Create(none)!));

            (PropertyHandle missing, Func<string> read) = fixture.MakeHandle(ZnTypeRef.EntityRef, "7/99");
            Control editor = new SceneObjectRefPropertyEditor(null).Create(missing)!;
            Assert.Equal("Missing (7/99)", LabelOf(editor));
            Assert.Equal("7/99", read()); // 表示するだけで、値は消さない(相手が戻れば復活する)

            // 値が変われば表示も追従する(自編集 / Undo と同じ経路)。
            missing.SetString("3");
            Assert.Equal("Door", LabelOf(editor));
        }

        [AvaloniaFact]
        public void TypeMismatch_IsShownAsMissing()
        {
            var fixture = new Fixture();
            (PropertyHandle handle, _) = fixture.MakeHandle(ZnTypeRef.ComponentRef("LightComponent"), "#30");
            Assert.StartsWith("Missing", LabelOf(new SceneObjectRefPropertyEditor(null).Create(handle)!));
        }

        [AvaloniaFact]
        public void OtherProperties_AreLeftToTheBuiltInEditors()
        {
            var fixture = new Fixture();
            (PropertyHandle handle, _) = fixture.MakeHandle(ZnTypeRef.String, "plain");
            Assert.Null(new SceneObjectRefPropertyEditor(null).Create(handle));
        }
    }
}
