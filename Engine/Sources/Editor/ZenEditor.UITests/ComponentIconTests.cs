using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.SceneOutliner.Views;
using ZenEditor.UI;

namespace ZenEditor.UITests;

public sealed class ComponentIconTests
{
    private static ComponentInstance Component(string name) =>
        new(new ZnClass { Id = default, Name = name }, new StructValue());

    [AvaloniaFact]
    public void Outliner_UsesCurrentComponents_AndRefreshesBoundImage()
    {
        var entity = new Entity("名前は自由");
        entity.AddComponent(Component("TransformComponent"));
        var light = Component("DirectionalLightComponent");
        entity.AddComponent(light);
        var vm = new EntityTreeItemViewModel(entity);
        var cell = new OutlinerItemCell { DataContext = vm };
        var window = new Window { Content = cell, Width = 240, Height = 60 };
        window.Show();
        try
        {
            var image = cell.GetVisualDescendants().OfType<Avalonia.Controls.Image>().Single();
            Assert.True(image.IsEffectivelyVisible);
            Assert.Same(ComponentIcons.Resolve(light.Type.Name), image.Source);
            entity.RemoveComponent(light);
            vm.RefreshIcon();
            Assert.Same(ComponentIcons.Resolve("TransformComponent"), image.Source);
            entity.TypeLabel = "Prefab";
            vm.RefreshIcon();
            Assert.Same(ComponentIcons.Resolve("Prefab"), image.Source);
        }
        finally { window.Close(); }
    }

    [AvaloniaFact]
    public void Details_ResolvesTypeRegardlessOfDisplayName_AndSupportsMultiSelection()
    {
        var component = Component("BoxColliderComponent");
        component.Name = "当たり判定";
        var single = new DetailRow { Kind = DetailRowKind.ComponentHeader, Component = component, Header = component.Name };
        var multi = new DetailRow { Kind = DetailRowKind.ComponentHeader, ComponentTypeName = component.Type.Name };
        Assert.Same(ComponentIcons.Resolve("BoxColliderComponent"), single.Icon);
        Assert.Same(single.Icon, multi.Icon);
        Assert.Null(new DetailRow { Kind = DetailRowKind.CategoryHeader }.Icon);
        Assert.Same(ComponentIcons.Generic, ComponentIcons.Resolve("UnknownPluginComponent"));
        Assert.NotSame(ComponentIcons.Resolve("PointLightComponent"), ComponentIcons.Resolve("SpotLightComponent"));
    }
}
