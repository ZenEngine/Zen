using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Entity のコンポーネント階層(Spatial の親子)のモデル規則を固定する。
    /// C++ <c>Entity</c> と同じ: 最初の Spatial=ルート、以降は親 Spatial 配下、非 Spatial はフラット。
    /// </summary>
    public class ComponentHierarchyTests
    {
        private static ComponentInstance Spatial(string name) =>
            new(new ZnClass { Id = name, Name = name }, new StructValue(), isSpatial: true) { Name = name };

        private static ComponentInstance Plain(string name) =>
            new(new ZnClass { Id = name, Name = name }, new StructValue(), isSpatial: false) { Name = name };

        [Fact]
        public void FirstSpatial_BecomesRoot()
        {
            var entity = new Entity();
            ComponentInstance root = Spatial("Root");

            entity.AddComponent(root);

            Assert.Same(root, entity.RootSpatial);
            Assert.Null(root.Parent);
        }

        [Fact]
        public void Spatial_WithoutParent_AttachesUnderRoot()
        {
            var entity = new Entity();
            ComponentInstance root = Spatial("Root");
            ComponentInstance child = Spatial("Child");

            entity.AddComponent(root);
            entity.AddComponent(child);

            Assert.Same(root, child.Parent);
            Assert.Contains(child, root.Children);
        }

        [Fact]
        public void Spatial_WithExplicitParent_AttachesUnderIt()
        {
            var entity = new Entity();
            ComponentInstance root = Spatial("Root");
            ComponentInstance mid = Spatial("Mid");
            ComponentInstance leaf = Spatial("Leaf");

            entity.AddComponent(root);
            entity.AddComponent(mid);
            entity.AddComponent(leaf, mid);

            Assert.Same(mid, leaf.Parent);
            Assert.Contains(leaf, mid.Children);
        }

        [Fact]
        public void NonSpatial_StaysFlat()
        {
            var entity = new Entity();
            ComponentInstance root = Spatial("Root");
            ComponentInstance plain = Plain("Light");

            entity.AddComponent(root);
            entity.AddComponent(plain);

            Assert.Null(plain.Parent);
            Assert.Empty(root.Children);
            Assert.Contains(plain, entity.Components);
        }

        [Fact]
        public void Reparent_MovesUnderNewSpatialParent()
        {
            var entity = new Entity();
            ComponentInstance root = Spatial("Root");
            ComponentInstance a = Spatial("A");
            ComponentInstance b = Spatial("B");
            entity.AddComponent(root);
            entity.AddComponent(a); // root の子
            entity.AddComponent(b); // root の子

            Assert.True(entity.CanReparentComponent(b, a));
            entity.ReparentComponent(b, a, 0);

            Assert.Same(a, b.Parent);
            Assert.Contains(b, a.Children);
            Assert.DoesNotContain(b, root.Children);
        }

        [Fact]
        public void CannotReparent_Root_NonSpatial_Cycle_OrNonSpatialTarget()
        {
            var entity = new Entity();
            ComponentInstance root = Spatial("Root");
            ComponentInstance a = Spatial("A");
            ComponentInstance plain = Plain("Light");
            entity.AddComponent(root);
            entity.AddComponent(a);   // root の子
            entity.AddComponent(plain);

            Assert.False(entity.CanReparentComponent(root, a));     // ルートは付け替え不可
            Assert.False(entity.CanReparentComponent(plain, root)); // 非 Spatial は付け替え不可
            Assert.False(entity.CanReparentComponent(a, plain));    // 落とし先が非 Spatial は不可
            Assert.False(entity.CanReparentComponent(root, a));     // 自分の子孫(a)へルートは落とせない=循環
            Assert.False(entity.CanReparentComponent(a, a));        // 自分自身へは不可
        }
    }
}
