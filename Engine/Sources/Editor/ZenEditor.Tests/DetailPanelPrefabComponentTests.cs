using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 派生エンティティ(Prefab インスタンス)の詳細パネル: コンポーネント見出しが「テンプレート由来」と
    /// 「このインスタンスで足した」を区別する。判定は Core の一般概念 DerivedFrom だけ(基盤は Prefab を知らない)。
    /// </summary>
    public class DetailPanelPrefabComponentTests
    {
        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Avalonia.Controls.Control? Create(PropertyHandle handle) => null;
        }

        private static ComponentInstance Component(TypeRegistry reg, string className, object? derivedFrom)
        {
            ZnClass cls = reg.FindClass(className)!;
            return new ComponentInstance(cls, DefaultValues.ForClass(reg, cls)) { DerivedFrom = derivedFrom };
        }

        [Fact]
        public void DerivedEntity_MarksTemplateComponents_AndInstanceAddedComponents()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var vm = new DetailPanelViewModel(undo: null, registry: reg, selection: new SelectionService(), editors: new NullEditors());

            var marker = new object(); // 派生マーカ(中身は不透明。Prefab 側では PrefabLink)
            var instance = new Entity("Instance") { DerivedFrom = marker };
            instance.AddComponent(Component(reg, "StaticMeshComponent", marker)); // テンプレート由来
            instance.AddComponent(Component(reg, "PointLightComponent", null));   // インスタンスで足した
            vm.SetEntities(new[] { instance });

            DetailRow mesh = vm.Rows.Single(r => r.IsComponentHeader && r.Header == "StaticMeshComponent");
            DetailRow light = vm.Rows.Single(r => r.IsComponentHeader && r.Header == "PointLightComponent");
            Assert.True(mesh.IsDerivedComponent);
            Assert.False(mesh.IsAddedComponent);
            Assert.False(light.IsDerivedComponent);
            Assert.True(light.IsAddedComponent);
        }

        [Fact]
        public void PlainEntity_ShowsNoMarks()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var vm = new DetailPanelViewModel(undo: null, registry: reg, selection: new SelectionService(), editors: new NullEditors());

            var plain = new Entity("Plain");
            plain.AddComponent(Component(reg, "StaticMeshComponent", null));
            vm.SetEntities(new[] { plain });

            DetailRow mesh = vm.Rows.Single(r => r.IsComponentHeader);
            Assert.False(mesh.IsDerivedComponent);
            Assert.False(mesh.IsAddedComponent); // 派生エンティティでなければ「足した」扱いにしない
        }
    }
}
