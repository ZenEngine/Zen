using System.Linq;
using Xunit;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 複数エンティティ選択の詳細パネル: 全エンティティが共通して持つコンポーネント型ごとにグループ化され、
    /// 値が割れたプロパティは「複数の値」になる(代表コンポーネント 1 個に潰して Transform 以外が消えない)。
    /// </summary>
    public class DetailPanelMultiEntityTests
    {
        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Avalonia.Controls.Control? Create(PropertyHandle handle) => null;
        }

        private static Entity MakeEntity(TypeRegistry reg, string name, bool withLight, bool castShadow)
        {
            var e = new Entity(name);
            ZnClass mesh = reg.FindClass("StaticMeshComponent")!;
            StructValue meshValues = DefaultValues.ForClass(reg, mesh);
            meshValues.Fields["bCastShadow"] = new ScalarValue(castShadow);
            e.AddComponent(new ComponentInstance(mesh, meshValues));
            if (withLight)
            {
                ZnClass light = reg.FindClass("PointLightComponent")!;
                e.AddComponent(new ComponentInstance(light, DefaultValues.ForClass(reg, light)));
            }
            return e;
        }

        [Fact]
        public void MultiSelect_GroupsByCommonComponentType()
        {
            TypeRegistry reg = MockSchemaProvider.Build();
            var selection = new SelectionService();
            var vm = new DetailPanelViewModel(undo: null, registry: reg, selection: selection, editors: new NullEditors());

            Entity a = MakeEntity(reg, "A", withLight: true, castShadow: true);
            Entity b = MakeEntity(reg, "B", withLight: false, castShadow: false);
            vm.SetEntities(new[] { a, b });

            // 共通する StaticMeshComponent の見出しは出る。片方にしか無い PointLight は出ない。
            var headers = vm.Rows.Where(r => r.Kind == DetailRowKind.ComponentHeader).Select(r => r.Header).ToArray();
            Assert.Contains("StaticMeshComponent", headers);
            Assert.DoesNotContain("PointLightComponent", headers);
            // 複数選択では削除ボタン(Component 付き見出し)を出さない。
            Assert.All(vm.Rows.Where(r => r.Kind == DetailRowKind.ComponentHeader), r => Assert.False(r.CanRemoveComponent));

            // 値が割れた bCastShadow は複数値、共通の値は単一。
            DetailRow shadow = vm.Rows.First(r => r.Header == "Cast Shadow");
            Assert.True(shadow.Handle!.HasMultipleValues());
            Assert.Equal("2 entities", vm.ObjectTitle);
        }
    }
}
