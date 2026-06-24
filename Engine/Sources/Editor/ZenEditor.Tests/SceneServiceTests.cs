using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    public class SceneServiceTests
    {
        private static SceneService Make() => new(new AssetManager(new AssetTypeRegistry()));

        [Fact]
        public void NoActiveScene_Initially()
        {
            SceneService svc = Make();
            Assert.Null(svc.ActiveScene);
            Assert.Null(svc.ActiveScenePath);
        }

        [Fact]
        public async Task OpenScene_NonexistentPath_ReturnsFalse()
        {
            SceneService svc = Make();
            bool raised = false;
            svc.ActiveSceneChanged += () => raised = true;

            bool ok = await svc.OpenSceneAsync("/__no_such_scene__.znasset");

            Assert.False(ok);
            Assert.Null(svc.ActiveScene);
            Assert.False(raised);
        }
    }
}
