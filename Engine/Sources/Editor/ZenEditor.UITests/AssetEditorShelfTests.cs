using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using System.Linq;
using Xunit;
using ZenEditor.Primitives;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>アセットエディタ共通シェルフ(Save/Browse 固定+固有ボタン領域)の結線テスト。</summary>
    public sealed class AssetEditorShelfTests
    {
        [AvaloniaFact]
        public void SaveButton_FollowsDirtyState()
        {
            bool saved = false;
            var shelf = new AssetEditorShelf
            {
                SaveCommand = new CommunityToolkit.Mvvm.Input.RelayCommand(() => saved = true),
            };
            var window = new Window { Content = shelf };
            window.Show();

            Button save = shelf.GetVisualDescendants().OfType<Button>().First(b => b.Name == "SaveButton");
            Assert.False(save.IsEnabled); // 未編集では押せない

            shelf.IsDirty = true;
            Assert.True(save.IsEnabled);

            save.Command!.Execute(null);
            Assert.True(saved);
            window.Close();
        }

        [AvaloniaFact]
        public void BrowseButton_UsesRevealHook_AndAssetValidity()
        {
            AssetId revealed = default;
            EditorUI.RevealAsset = id => revealed = id;
            try
            {
                var shelf = new AssetEditorShelf();
                var window = new Window { Content = shelf };
                window.Show();

                Button browse = shelf.GetVisualDescendants().OfType<Button>()
                    .First(b => b.Name == "BrowseButton");
                Assert.False(browse.IsEnabled); // 対象アセット無し

                var id = new AssetId(1, 2);
                shelf.TargetAsset = id;
                Assert.True(browse.IsEnabled);

                // クリック相当(Click ハンドラはコード結線)。
                browse.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
                Assert.Equal(id, revealed);
                window.Close();
            }
            finally
            {
                EditorUI.RevealAsset = null; // 静的フックをテスト間で漏らさない
            }
        }

        [AvaloniaFact]
        public void ReimportButton_FollowsHooks_AndAssetValidity()
        {
            AssetId reimported = default;
            var id = new AssetId(3, 4);
            EditorUI.CanReimportAsset = target => target == id; // この id だけ取り込み由来
            EditorUI.ReimportAsset = target => { reimported = target; return System.Threading.Tasks.Task.FromResult(true); };
            try
            {
                var shelf = new AssetEditorShelf();
                var window = new Window { Content = shelf };
                window.Show();

                Button reimport = shelf.GetVisualDescendants().OfType<Button>().First(b => b.Name == "ReimportButton");
                Assert.False(reimport.IsEnabled); // 対象アセット無し

                shelf.TargetAsset = new AssetId(9, 9); // 取り込み由来でない
                Assert.False(reimport.IsEnabled);

                shelf.TargetAsset = id;
                Assert.True(reimport.IsEnabled);

                reimport.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
                Assert.Equal(id, reimported);
                window.Close();
            }
            finally
            {
                EditorUI.CanReimportAsset = null;
                EditorUI.ReimportAsset = null;
            }
        }
    }
}
