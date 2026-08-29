using Xunit;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Custom ノードの Code(Slang)編集子は DetailPanel の共有 registry ではなく、CustomNode の
    /// クラス Id に紐づく customization で差す。他のノード型には解決されない(= 他エディタへ漏れない)。
    /// </summary>
    public sealed class CustomNodeDetailsTests
    {
        private static DetailCustomizationRegistry Registry() =>
            new(registry: null, new IDetailCustomizationRegistration[] { new CustomNodeDetailsRegistration() });

        [Fact]
        public void Resolve_CustomNode_ReturnsCodeCustomization()
        {
            var cls = new ZnClass { Id = ConfigReflector.TypeIdOf(typeof(CustomNode)), Name = "Custom" };

            var resolved = Registry().Resolve(new[] { cls });

            Assert.Single(resolved);
            Assert.IsType<CustomNodeDetails>(resolved[0]);
        }

        [Fact]
        public void Resolve_OtherNode_DoesNotLeakCodeCustomization()
        {
            var cls = new ZnClass { Id = ConfigReflector.TypeIdOf(typeof(CommentNode)), Name = "Comment" };

            Assert.Empty(Registry().Resolve(new[] { cls }));
        }
    }
}
