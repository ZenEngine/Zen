using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.AssetTools.Controls;
using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools.Dialogs
{
    /// <summary>削除ダイアログでユーザーが選んだ行動。</summary>
    public enum DeleteAssetsChoice
    {
        Cancel,

        /// <summary>参照を壊したまま削除(Missing として残る)。</summary>
        ForceDelete,

        /// <summary>参照元の参照を <see cref="DeleteAssetsDecision.Replacement"/> へ付け替えてから削除。</summary>
        ReplaceReferences,
    }

    public readonly record struct DeleteAssetsDecision(DeleteAssetsChoice Choice, AssetId Replacement)
    {
        public static readonly DeleteAssetsDecision Cancelled = new(DeleteAssetsChoice.Cancel, AssetId.Empty);
    }

    /// <summary>
    /// 「参照が残っているアセットを削除しようとしている」ときの 3 択ダイアログ:
    /// <b>参照を置換して削除</b> / <b>強制削除</b> / <b>キャンセル</b>(既定 = キャンセル)。
    /// 参照元は <see cref="AssetListView"/>(タイル/行を切替可)で一覧し、置換先は
    /// <see cref="AssetPickerButton"/> で選ぶ(削除対象と同じ型・対象自身は除外)。
    /// 削除対象の型が混在しているときは置換不可(型ごとに置換先を選ぶ UI は持たない)。
    /// owner が無い(ヘッドレス)ときはキャンセルを返す。
    /// </summary>
    public sealed class DeleteAssetsDialog : Window
    {
        public static Task<DeleteAssetsDecision> ShowAsync(
            Window? owner,
            AssetDeleteGuard.Result check,
            IAssetRegistry registry,
            IAssetTypeRegistry types,
            IThumbnailService? thumbnails)
        {
            if (owner == null)
            {
                return Task.FromResult(DeleteAssetsDecision.Cancelled);
            }
            return new DeleteAssetsDialog(check, registry, types, thumbnails).ShowDialog<DeleteAssetsDecision>(owner);
        }

        private readonly AssetPickerButton _picker;
        private readonly Button _replace;

        private DeleteAssetsDialog(
            AssetDeleteGuard.Result check, IAssetRegistry registry, IAssetTypeRegistry types, IThumbnailService? thumbnails)
        {
            Title = "Delete Assets";
            Width = 620;
            Height = 480;
            MinWidth = 480;
            MinHeight = 360;
            WindowStartupLocation = WindowStartupLocation.CenterOwner;

            var targets = new HashSet<AssetId>(check.Targets.Select(t => t.AssetId));
            AssetTypeId[] targetTypes = check.Targets.Select(t => t.TypeId).Where(t => t.IsValid).Distinct().ToArray();
            bool canReplace = targetTypes.Length == 1;
            AssetTypeId replaceType = canReplace ? targetTypes[0] : AssetTypeId.None;

            string targetLabel = check.Targets.Count == 1
                ? $"「{AssetListItem.FromRecord(check.Targets[0]).Name}」"
                : $"{check.Targets.Count} 件のアセット";
            var message = new TextBlock
            {
                Text = $"{targetLabel}は次の {check.Referencers.Count} 件から参照されています。",
                TextWrapping = TextWrapping.Wrap,
            };

            // 参照元一覧(共有ウィジェット)。タイル/行の切替は右上のトグル。
            var list = new AssetListView
            {
                ViewMode = AssetListViewMode.Tiles,
                SelectionMode = SelectionMode.Multiple,
                Registry = registry,
                Types = types,
                Thumbnails = thumbnails,
                ItemsSource = check.Referencers.Select(r => AssetListItem.FromRecord(r, types)).ToArray(),
            };
            // Segoe Fluent の私用領域文字はエスケープで書く(生文字は不可視で消失しやすい)。ViewAll(グリッド)/List。
            var tilesToggle = new ToggleButton { Content = "\uE80A", IsChecked = true, MinWidth = 28, Padding = new Thickness(4, 2) };
            var rowsToggle = new ToggleButton { Content = "\uEA37", MinWidth = 28, Padding = new Thickness(4, 2) };
            foreach (ToggleButton t in new[] { tilesToggle, rowsToggle })
            {
                t.FontFamily = new FontFamily("Segoe Fluent Icons,Segoe MDL2 Assets");
                ToolTip.SetTip(t, t == tilesToggle ? "タイル表示" : "行表示");
            }
            tilesToggle.IsCheckedChanged += (_, _) =>
            {
                if (tilesToggle.IsChecked == true) { rowsToggle.IsChecked = false; list.ViewMode = AssetListViewMode.Tiles; }
                else if (rowsToggle.IsChecked != true) { tilesToggle.IsChecked = true; }
            };
            rowsToggle.IsCheckedChanged += (_, _) =>
            {
                if (rowsToggle.IsChecked == true) { tilesToggle.IsChecked = false; list.ViewMode = AssetListViewMode.Rows; }
                else if (tilesToggle.IsChecked != true) { rowsToggle.IsChecked = true; }
            };
            var header = new DockPanel();
            var toggles = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2 };
            toggles.Children.Add(tilesToggle);
            toggles.Children.Add(rowsToggle);
            DockPanel.SetDock(toggles, Dock.Right);
            header.Children.Add(toggles);
            header.Children.Add(new TextBlock { Text = "参照元", VerticalAlignment = VerticalAlignment.Center, Opacity = 0.7 });

            // 置換先ピッカー(同型・対象自身を除外)。
            _picker = new AssetPickerButton
            {
                Registry = registry,
                Types = types,
                Thumbnails = thumbnails,
                Filter = r => canReplace && r.TypeId == replaceType && !targets.Contains(r.AssetId),
                IsEnabled = canReplace,
                MinWidth = 260,
            };
            var replaceRow = new DockPanel();
            var replaceLabel = new TextBlock
            {
                Text = "置換先:",
                VerticalAlignment = VerticalAlignment.Center,
                Margin = new Thickness(0, 0, 8, 0),
            };
            DockPanel.SetDock(replaceLabel, Dock.Left);
            replaceRow.Children.Add(replaceLabel);
            replaceRow.Children.Add(_picker);
            var replaceHint = new TextBlock
            {
                Text = canReplace
                    ? "参照元のこのアセットへの参照を置換先へ付け替えてから削除します。"
                    : "削除対象の型が混在しているため、参照の置換はできません。",
                Opacity = 0.6,
                TextWrapping = TextWrapping.Wrap,
                FontSize = 11,
            };

            _replace = new Button { Content = "参照を置換して削除", MinWidth = 120, IsEnabled = false };
            _replace.Click += (_, _) => Close(new DeleteAssetsDecision(DeleteAssetsChoice.ReplaceReferences, _picker.SelectedId));
            _picker.PropertyChanged += (_, e) =>
            {
                if (e.Property == AssetPickerButton.SelectedIdProperty)
                {
                    _replace.IsEnabled = _picker.SelectedId.IsValid;
                }
            };
            var force = new Button { Content = "強制削除", MinWidth = 90 };
            ToolTip.SetTip(force, "参照を壊したまま削除します(参照元では Missing になります)");
            force.Click += (_, _) => Close(new DeleteAssetsDecision(DeleteAssetsChoice.ForceDelete, AssetId.Empty));
            // 既定 = キャンセル(Enter/Esc とも)。破壊的操作の誤爆防止。
            var cancel = new Button { Content = "キャンセル", IsDefault = true, IsCancel = true, MinWidth = 90 };
            cancel.Click += (_, _) => Close(DeleteAssetsDecision.Cancelled);

            var buttons = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                HorizontalAlignment = HorizontalAlignment.Right,
                Spacing = 8,
                Children = { _replace, force, cancel },
            };

            var grid = new Grid
            {
                Margin = new Thickness(16),
                RowDefinitions = new RowDefinitions("Auto,Auto,*,Auto,Auto,Auto"),
                RowSpacing = 8,
            };
            grid.Children.Add(message);
            Grid.SetRow(header, 1);
            grid.Children.Add(header);
            Grid.SetRow(list, 2);
            grid.Children.Add(list);
            Grid.SetRow(replaceRow, 3);
            grid.Children.Add(replaceRow);
            Grid.SetRow(replaceHint, 4);
            grid.Children.Add(replaceHint);
            Grid.SetRow(buttons, 5);
            grid.Children.Add(buttons);
            Content = grid;

            // 閉じるボタン(×)は結果なし = default(DeleteAssetsDecision) = Cancel。
            Opened += (_, _) => cancel.Focus();
        }
    }
}
