using System.Collections.Generic;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Tests
{
    public class SceneServiceTests
    {
        // 空のレジストリ(走査なし)= どの id も解決できない → LoadAssetAsync は無効ハンドルを返す。
        private static SceneService Make()
        {
            var mount = new ContentMount(new List<PathPair>());
            return new(new AssetManager(
                new AssetTypeRegistry(),
                new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null),
                mount));
        }

        [Fact]
        public void NoActiveScene_Initially()
        {
            SceneService svc = Make();
            Assert.Null(svc.ActiveScene);
            Assert.False(svc.ActiveSceneId.IsValid);
        }

        [Fact]
        public async Task OpenScene_UnknownId_ReturnsFalse()
        {
            SceneService svc = Make();
            bool raised = false;
            svc.ActiveSceneChanged += () => raised = true;

            // 未知の id → registry が解決失敗 → 無効ハンドル → false。状態は変わらずイベントも出ない。
            bool ok = await svc.OpenSceneAsync((AssetId<WorldAsset>)AssetId.New());

            Assert.False(ok);
            Assert.Null(svc.ActiveScene);
            Assert.False(raised);
        }
    }
}
