using System.ComponentModel;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using ZenEditor.Controls;
using ZenEditor.UI;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// UI テーマ確認用のウィジェットギャラリータブ。データバインドは行わず、
    /// ゲームエンジンエディタで使う各種コントロールを並べて見た目を点検するためだけの画面。
    /// 二重オープンはタブの重複判定キーで防ぐ(既存があれば前面化)。
    /// </summary>
    public partial class ThemeGalleryView : UserControl
    {
        private const string TabDedupeKey = "ThemeGallery";

        public ThemeGalleryView()
        {
            InitializeComponent();
        }

        /// <summary>ギャラリータブを開く(既に開いていれば前面化)。</summary>
        public static void ShowSingleton()
        {
            // メニュー項目クリック直後はメニューが閉じて元の窓が再アクティブ化されるため、
            // 次サイクルで開かないと背面に回ってしまう。
            Dispatcher.UIThread.Post(() =>
            {
                if (EditorTabWindow.TryActivateExisting(TabDedupeKey))
                {
                    return;
                }
                EditorTabWindow.Open(new ThemeGalleryView(), new TabDocument(), TabDedupeKey);
            }, DispatcherPriority.Background);
        }

        /// <summary>タブ契約(タイトルのみ。状態を持たない静的ギャラリー)。</summary>
        private sealed class TabDocument : IEditorTabDocument
        {
            public event PropertyChangedEventHandler? PropertyChanged
            {
                add { }
                remove { }
            }

            public string TabTitle => "Theme Gallery";
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
