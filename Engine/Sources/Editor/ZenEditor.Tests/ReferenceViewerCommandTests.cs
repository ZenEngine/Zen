using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.ReferenceViewer;

namespace ZenEditor.Tests
{
    /// <summary>
    /// リファレンスビューアの「Show in Content Browser」コマンド。
    /// 中央レジストリへの登録・CanExecute(Missing/索引落ち)・実行(索引の現在パスで Reveal)を検証する。
    /// </summary>
    public class ReferenceViewerCommandTests
    {
        private const string CommandId = "ReferenceViewer.ShowInContentBrowser";

        /// <summary>索引の代役: 登録した AssetRecord を id で返すだけ。</summary>
        private sealed class FakeRegistry : IAssetRegistry
        {
            private readonly Dictionary<AssetId, AssetRecord> _records = new();

            public void Add(AssetRecord record) => _records[record.AssetId] = record;

            public IEnumerable<AssetRecord> Enumerate() => _records.Values;

            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = _records.Values.FirstOrDefault(r => r.Path == virtualPath);
                return record.AssetId.IsValid;
            }

            public bool TryGetAsset(AssetId id, out AssetRecord record) =>
                _records.TryGetValue(id, out record);
        }

        /// <summary>ナビゲータの代役: Reveal されたパスを記録するだけ。</summary>
        private sealed class FakeNavigator : IContentBrowserNavigator
        {
            public List<string> Revealed { get; } = new();
            public void RevealAsset(string assetVirtualPath) => Revealed.Add(assetVirtualPath);
        }

        private static (CommandRegistry commands, FakeRegistry registry, FakeNavigator navigator) Build()
        {
            var commands = new CommandRegistry();
            var menus = new MenuService(commands, new Keymap());
            var registry = new FakeRegistry();
            var navigator = new FakeNavigator();
            // コマンドが触らないグラフ系サービスは null で省く(注入契約自体は required)。
            var contribution = new ReferenceViewerContribution(
                commands, menus, references: null!, types: null!, thumbnails: null!,
                registry: registry, navigator: navigator);
            contribution.Contribute();
            return (commands, registry, navigator);
        }

        private static ReferenceNodeViewModel Node(AssetId id, string path, bool missing = false) =>
            new()
            {
                Id = id,
                Title = "Node",
                TypeName = "Type",
                VirtualPath = path,
                Depth = 1,
                IsMissing = missing,
            };

        private static CommandContext Ctx(object? source) => new() { Source = source };

        [Fact]
        public void Command_IsRegistered()
        {
            var (commands, _, _) = Build();
            Assert.True(commands.TryGet(CommandId, out _));
        }

        [Fact]
        public void CanExecute_False_ForMissingNode()
        {
            var (commands, registry, _) = Build();
            var id = new AssetId(1, 0);
            registry.Add(new AssetRecord("/A.znasset", id, new AssetTypeId(1)));
            // Missing ノードは索引に居ても無効(壊れた参照表示のための表示用ノード)。
            Assert.False(commands.CanExecute(CommandId, Ctx(Node(id, "/A.znasset", missing: true))));
        }

        [Fact]
        public void CanExecute_False_WhenAssetNoLongerIndexed()
        {
            var (commands, _, _) = Build();
            // スナップショット後に削除されたアセット: ノードは正常でも索引に無ければ無効。
            Assert.False(commands.CanExecute(CommandId, Ctx(Node(new AssetId(2, 0), "/Gone.znasset"))));
        }

        [Fact]
        public void CanExecute_False_ForNonNodeSource()
        {
            var (commands, _, _) = Build();
            Assert.False(commands.CanExecute(CommandId, Ctx(null)));
            Assert.False(commands.CanExecute(CommandId, Ctx("not a node")));
        }

        [Fact]
        public void Execute_Reveals_CurrentIndexedPath()
        {
            var (commands, registry, navigator) = Build();
            var id = new AssetId(3, 0);
            // ノードの VirtualPath はスナップショット時点の古いパス。索引側が現在の真実。
            registry.Add(new AssetRecord("/Moved/B.znasset", id, new AssetTypeId(1)));

            Assert.True(commands.TryInvoke(CommandId, Ctx(Node(id, "/Old/B.znasset"))));
            Assert.Equal(new[] { "/Moved/B.znasset" }, navigator.Revealed);
        }
    }
}
