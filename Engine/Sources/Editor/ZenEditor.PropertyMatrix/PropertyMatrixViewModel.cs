using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.ComponentModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using Avalonia.Controls.Templates;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;

namespace ZenEditor.PropertyMatrix
{
    /// <summary>マトリクスへ載せるロード済みアセット 1 個(id / 仮想パス / 実体)。</summary>
    public sealed record LoadedAsset(AssetId Id, string VirtualPath, Asset Asset);

    /// <summary>「Columns」ドロップダウンの 1 項目。ピン留めすると表の列になる。</summary>
    public sealed partial class PropertyMatrixColumnOption : ObservableObject
    {
        public required Property Property { get; init; }

        public string Header => Property.EffectiveDisplayName;

        public string Category => Property.Category;

        [ObservableProperty]
        public partial bool IsPinned { get; set; }
    }

    /// <summary>
    /// プロパティマトリクス。複数アセットを行、共通プロパティを列にした表で個別編集し、
    /// 行選択(複数可)を右の詳細パネルで一括編集する。値の真実はロード済みアセット本体
    /// (AssetManager キャッシュと同一インスタンス)なので、他のエディタ窓と編集が食い違わない。
    /// dirty は AssetManager が INPC で自動追跡し、Save / Save All がまとめて書き出す。
    /// Undo はこの窓ローカル(<see cref="Undo"/>)。
    /// </summary>
    public sealed partial class PropertyMatrixViewModel : ObservableObject, IEditorTabDocument, IDisposable
    {
        /// <summary>タブ契約: 見出しは Title 連動。閉じたら購読を解く。</summary>
        string IEditorTabDocument.TabTitle => Title;

        /// <summary>タブ契約: 1 行でも未保存があれば見出しに *(DirtyCount の変化で追従)。</summary>
        bool IEditorTabDocument.IsDirty => DirtyCount > 0;

        void IEditorTabDocument.OnTabClosed() => Dispose();

        private const int DefaultPinnedColumns = 6;

        private readonly IAssetManager _assets;
        private readonly IAssetTypeRegistry _types;
        private readonly IAssetRegistry _registry;
        private readonly IPropertyEditorRegistry _editors;
        private readonly IAssetEditorService? _editorService;
        private readonly IClipboardService? _clipboard;
        private readonly IDetailCustomizationRegistry? _customizations;

        private PropertyMatrixSchema? _schema;
        private List<PropertyMatrixRow> _allRows = new();
        private bool _disposed;

        /// <summary>この窓ローカルの Undo 履歴(セル編集/詳細パネル編集の両方が積む)。</summary>
        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        /// <summary>表示中(フィルタ後)の行。表の Source が参照する。</summary>
        public ObservableCollection<PropertyMatrixRow> Rows { get; } = new();

        /// <summary>共通フィールドのうち列にできるもの(ピン留めトグル付き)。</summary>
        public ObservableCollection<PropertyMatrixColumnOption> ColumnOptions { get; } = new();

        /// <summary>現在の行選択(表の RowSelection をミラー。詳細パネルの編集対象)。</summary>
        public IReadOnlyList<PropertyMatrixRow> SelectedRows { get; private set; } = Array.Empty<PropertyMatrixRow>();

        /// <summary>右側の詳細パネル(選択行を N 対象で編集)。アセット集合を差し替えるたびに作り直す。</summary>
        [ObservableProperty]
        public partial DetailPanelViewModel? Details { get; set; }

        /// <summary>表の列付きソース。ピン留め列が変わるたびに作り直す(列集合は生成時に固定されるため)。</summary>
        [ObservableProperty]
        public partial FlatTreeDataGridSource<PropertyMatrixRow>? Source { get; set; }

        [ObservableProperty]
        public partial string Title { get; set; } = "Property Matrix";

        [ObservableProperty]
        public partial string Status { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsLoading { get; set; }

        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(SaveAllCommand))]
        public partial int DirtyCount { get; set; }

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(SaveSelectedCommand))]
        public partial int SelectedDirtyCount { get; set; }

        public string DirtyText => DirtyCount == 0 ? "No unsaved changes" : $"{DirtyCount} unsaved";

        public PropertyMatrixViewModel(
            IAssetManager assets,
            IAssetTypeRegistry types,
            IAssetRegistry registry,
            IPropertyEditorRegistry editors,
            IAssetEditorService? editorService = null,
            IClipboardService? clipboard = null,
            IDetailCustomizationRegistry? customizations = null)
        {
            _assets = assets;
            _types = types;
            _registry = registry;
            _editors = editors;
            _editorService = editorService;
            _clipboard = clipboard;
            _customizations = customizations;

            _assets.DirtyChanged += OnDirtyChanged;
            Undo.Changed += () =>
            {
                UndoEditCommand.NotifyCanExecuteChanged();
                RedoEditCommand.NotifyCanExecuteChanged();
            };
            Source = BuildSource();
        }

        partial void OnSearchTextChanged(string value) => ApplyFilter();

        partial void OnDirtyCountChanged(int value) => OnPropertyChanged(nameof(DirtyText));

        // ===== ロード =====

        /// <summary>id 群を AssetManager 経由でロードして表に載せる(解決できない id は黙って落とす)。</summary>
        public async Task LoadAsync(IReadOnlyList<AssetId> ids)
        {
            IsLoading = true;
            Status = $"Loading {ids.Count} asset(s)…";
            var loaded = new List<LoadedAsset>(ids.Count);
            int failed = 0;
            foreach (AssetId id in ids.Distinct())
            {
                if (!_registry.TryGetAsset(id, out AssetRecord record))
                {
                    failed++;
                    continue;
                }
                AssetHandle<Asset> handle = await _assets.LoadAssetAsync<Asset>(id);
                if (_assets.TryGet(handle, out Asset asset))
                {
                    loaded.Add(new LoadedAsset(id, record.Path, asset));
                }
                else
                {
                    failed++;
                }
            }
            if (_disposed)
            {
                return;
            }
            SetAssets(loaded);
            IsLoading = false;
            if (failed > 0)
            {
                Status = $"{loaded.Count} loaded, {failed} could not be loaded";
            }
        }

        /// <summary>
        /// ロード済みアセット集合を表へ載せる(スキーマ結合・列候補・詳細パネルを作り直す)。
        /// <see cref="LoadAsync"/> の後段。テストからは直接呼ぶ。
        /// </summary>
        public void SetAssets(IReadOnlyList<LoadedAsset> loaded)
        {
            DetachRows();

            Type[] clrTypes = loaded.Select(l => l.Asset.GetType()).Distinct().ToArray();
            PropertyMatrixSchema schema = PropertyMatrixSchema.Build(clrTypes);
            _schema = schema;

            _allRows = loaded.Select(l => new PropertyMatrixRow
            {
                AssetId = l.Id,
                Name = Path.GetFileNameWithoutExtension(l.VirtualPath),
                VirtualPath = l.VirtualPath,
                TypeName = TypeNameOf(l.Asset.GetType()),
                Asset = l.Asset,
                Class = schema.ClassOf(l.Asset.GetType()),
                Target = new NativeTarget(l.Asset),
                IsDirty = _assets.IsDirty(l.Id),
            }).ToList();
            foreach (PropertyMatrixRow row in _allRows)
            {
                row.Attach();
                row.ValuesChanged += () => OnRowValuesChanged(row);
            }

            // 列候補: 詳細パネルと同じ customization を通した「見えるフィールド」のうちセルに収まるもの
            // (HideProperty/HideCategory された物は列にもならない。並びも customization 後のカテゴリ順)。
            // 最初の数個を既定でピン留めして空の表にしない。
            foreach (PropertyMatrixColumnOption old in ColumnOptions)
            {
                old.PropertyChanged -= OnColumnOptionChanged;
            }
            ColumnOptions.Clear();
            int pinned = 0;
            foreach (Property p in VisibleFields(schema, _allRows).Where(PropertyMatrixSchema.IsColumnCandidate))
            {
                var option = new PropertyMatrixColumnOption { Property = p, IsPinned = pinned++ < DefaultPinnedColumns };
                option.PropertyChanged += OnColumnOptionChanged;
                ColumnOptions.Add(option);
            }

            Details?.Dispose();
            var details = new DetailPanelViewModel(Undo, schema.Registry, new SelectionService(), _clipboard,
                editors: _editors, customizations: _customizations);
            details.ValueChanged += OnDetailsValueChanged;
            Details = details;

            Title = $"Property Matrix ({_allRows.Count})";
            ApplyFilter();
            RebuildSource(); // 列集合(ピン留め)が変わったので表を作り直す
            UpdateDirtyCount();
            Status = clrTypes.Length <= 1
                ? $"{_allRows.Count} asset(s), {schema.CommonFields.Count} properties"
                : $"{_allRows.Count} asset(s) of {clrTypes.Length} types, {schema.CommonFields.Count} common properties";
        }

        /// <summary>
        /// 詳細パネルが実際に表示するフィールド集合(customization 適用後・カテゴリ順)。表の列候補はこれに従う =
        /// 詳細パネルで隠されているプロパティは一括編集の表にも出ない(UE の Property Matrix と同じ扱い)。
        /// customization が足すカスタム行(ウィジェット)は列にならない(詳細パネル側だけ)。
        /// </summary>
        internal IReadOnlyList<Property> VisibleFields(PropertyMatrixSchema schema, IReadOnlyList<PropertyMatrixRow> rows)
        {
            if (_customizations == null || rows.Count == 0)
            {
                return schema.CommonFields;
            }
            var classes = rows.Select(r => r.Class).ToList();
            var targets = rows.Select(r => (IPropertyTarget)r.Target).ToList();
            var ctx = new DetailRowContext
            {
                Registry = schema.Registry,
                Editors = _editors,
                RequestRebuild = _ => { },
            };
            var builder = new DetailLayoutBuilder(ctx, classes, schema.CommonFields, targets);
            foreach (IDetailCustomization customization in _customizations.Resolve(classes))
            {
                // 壊れた customization が表ごと殺さないよう隔離(詳細パネルと同じ方針)。
                try
                {
                    customization.CustomizeDetails(builder);
                }
                catch (Exception ex)
                {
                    System.Diagnostics.Debug.WriteLine(
                        $"[PropertyMatrix] {customization.GetType().Name} failed: {ex.Message}");
                }
            }
            // 列候補を取るためだけの一時レイアウト。customization が預けた購読はここで解放する。
            using DetailLayout layout = builder.Freeze();
            return layout.Categories
                .SelectMany(c => c.Items)
                .Where(i => i.Property != null)
                .Select(i => i.Property!)
                .ToList();
        }

        private string TypeNameOf(Type type) =>
            _types.TryGetType(type, out AssetTypeDescriptor descriptor) ? descriptor.DisplayName : type.Name;

        // ===== 表(TreeDataGrid ソース) =====

        private void ApplyFilter()
        {
            PropertyMatrixRow[] keep = SelectedRows.ToArray();
            Rows.Clear();
            foreach (PropertyMatrixRow row in _allRows.Where(r => r.Matches(SearchText)))
            {
                Rows.Add(row);
            }
            Reselect(keep);
        }

        private void OnColumnOptionChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(PropertyMatrixColumnOption.IsPinned))
            {
                RebuildSource();
            }
        }

        /// <summary>全候補をピン留め / 全解除(ドロップダウンのボタン)。1 回だけ作り直す。</summary>
        [RelayCommand]
        private void PinAllColumns() => SetAllPinned(true);

        [RelayCommand]
        private void UnpinAllColumns() => SetAllPinned(false);

        private void SetAllPinned(bool pinned)
        {
            foreach (PropertyMatrixColumnOption option in ColumnOptions)
            {
                option.PropertyChanged -= OnColumnOptionChanged;
                option.IsPinned = pinned;
                option.PropertyChanged += OnColumnOptionChanged;
            }
            RebuildSource();
        }

        private void RebuildSource()
        {
            PropertyMatrixRow[] keep = SelectedRows.ToArray();
            Source = BuildSource();
            Reselect(keep);
        }

        private void Reselect(IReadOnlyList<PropertyMatrixRow> rows)
        {
            if (Source?.RowSelection is not { } selection)
            {
                return;
            }
            selection.BeginBatchUpdate();
            selection.Clear();
            foreach (PropertyMatrixRow row in rows)
            {
                int index = Rows.IndexOf(row);
                if (index >= 0)
                {
                    selection.Select(new IndexPath(index));
                }
            }
            selection.EndBatchUpdate();
            SyncSelection();
        }

        private FlatTreeDataGridSource<PropertyMatrixRow> BuildSource()
        {
            var source = new FlatTreeDataGridSource<PropertyMatrixRow>(Rows);
            source.Columns.Add(new TemplateColumn<PropertyMatrixRow>(
                "Name",
                new FuncDataTemplate<PropertyMatrixRow>((row, _) => row == null ? null : NameCell(row), supportsRecycling: false),
                null,
                new GridLength(200, GridUnitType.Pixel),
                new TemplateColumnOptions<PropertyMatrixRow>
                {
                    MinWidth = new GridLength(80, GridUnitType.Pixel),
                    CompareAscending = (a, b) => string.Compare(a?.Name, b?.Name, StringComparison.OrdinalIgnoreCase),
                    CompareDescending = (a, b) => string.Compare(b?.Name, a?.Name, StringComparison.OrdinalIgnoreCase),
                }));
            source.Columns.Add(new TextColumn<PropertyMatrixRow, string>(
                "Type", r => r.TypeName, new GridLength(110, GridUnitType.Pixel),
                new TextColumnOptions<PropertyMatrixRow>
                {
                    CompareAscending = (a, b) => string.Compare(a?.TypeName, b?.TypeName, StringComparison.OrdinalIgnoreCase),
                    CompareDescending = (a, b) => string.Compare(b?.TypeName, a?.TypeName, StringComparison.OrdinalIgnoreCase),
                }));
            foreach (PropertyMatrixColumnOption option in ColumnOptions.Where(o => o.IsPinned))
            {
                Property property = option.Property;
                source.Columns.Add(new TemplateColumn<PropertyMatrixRow>(
                    option.Header,
                    new FuncDataTemplate<PropertyMatrixRow>((row, _) => row == null ? null : PropertyCell(row, property), supportsRecycling: false),
                    null,
                    new GridLength(150, GridUnitType.Pixel),
                    new TemplateColumnOptions<PropertyMatrixRow>
                    {
                        MinWidth = new GridLength(60, GridUnitType.Pixel),
                        CompareAscending = (a, b) => CompareCell(a, b, property),
                        CompareDescending = (a, b) => CompareCell(b, a, property),
                    }));
            }
            source.Columns.Add(new TextColumn<PropertyMatrixRow, string>(
                "Path", r => r.VirtualPath, new GridLength(1, GridUnitType.Star),
                new TextColumnOptions<PropertyMatrixRow>
                {
                    MinWidth = new GridLength(120, GridUnitType.Pixel),
                    CompareAscending = (a, b) => string.Compare(a?.VirtualPath, b?.VirtualPath, StringComparison.OrdinalIgnoreCase),
                    CompareDescending = (a, b) => string.Compare(b?.VirtualPath, a?.VirtualPath, StringComparison.OrdinalIgnoreCase),
                }));
            source.RowSelection!.SingleSelect = false;
            source.RowSelection.SelectionChanged += (_, _) => SyncSelection();
            return source;
        }

        private int CompareCell(PropertyMatrixRow? a, PropertyMatrixRow? b, Property property)
        {
            if (_schema == null || a == null || b == null)
            {
                return 0;
            }
            PropertyValue? va = a.Target.Slot(property).Get();
            PropertyValue? vb = b.Target.Slot(property).Get();
            // 数値は数値順、それ以外は要約文字列順。
            if (va is ScalarValue sa && vb is ScalarValue sb && sa.Boxed is not string && sb.Boxed is not string
                && sa.Boxed != null && sb.Boxed != null)
            {
                return sa.AsDouble().CompareTo(sb.AsDouble());
            }
            if (va is EnumValue ea && vb is EnumValue eb)
            {
                return ea.Underlying.CompareTo(eb.Underlying);
            }
            return string.Compare(
                PropertyMatrixSchema.Summarize(_schema.Registry, property.Type, va),
                PropertyMatrixSchema.Summarize(_schema.Registry, property.Type, vb),
                StringComparison.OrdinalIgnoreCase);
        }

        /// <summary>名前セル: 未保存マーク + 名前。ダブルクリックでそのアセットのエディタを開く。</summary>
        private Control NameCell(PropertyMatrixRow row)
        {
            var mark = new TextBlock
            {
                VerticalAlignment = VerticalAlignment.Center,
                Width = 12,
                Foreground = new SolidColorBrush(Color.FromRgb(0xF0, 0xA0, 0x20)),
                [!TextBlock.TextProperty] = new Avalonia.Data.Binding(nameof(PropertyMatrixRow.DirtyMark)) { Source = row },
            };
            var name = new TextBlock
            {
                Text = row.Name,
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis,
            };
            ToolTip.SetTip(name, row.VirtualPath);
            var panel = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2, Margin = new Thickness(4, 0) };
            panel.Children.Add(mark);
            panel.Children.Add(name);
            panel.DoubleTapped += (_, e) =>
            {
                e.Handled = true;
                _ = OpenAssetAsync(row);
            };
            return panel;
        }

        /// <summary>
        /// プロパティセル: 詳細パネルと同じ編集子レジストリで単一対象の編集子を作る(型ごとの見た目と
        /// 挙動が詳細パネルと一致する)。編集子の無い型は要約テキスト。可視の間だけ行の値変更を購読する。
        /// </summary>
        private Control PropertyCell(PropertyMatrixRow row, Property property)
        {
            PropertyMatrixSchema schema = _schema!;
            var handle = new PropertyHandle(schema.Registry, property, new[] { row.Target.Slot(property) },
                Undo, refresh: RefreshAllRows);
            handle.Changed += () =>
            {
                // INPC を持たないアセットでも dirty になるよう明示。INPC 持ちには冪等。
                _assets.MarkDirty(row.AssetId);
                row.RaiseValuesChanged();
            };

            Control cell;
            Action refresh;
            if (_editors.Create(handle) is { } editor)
            {
                editor.HorizontalAlignment = HorizontalAlignment.Left;
                cell = new Border { Child = editor, Padding = new Thickness(4, 1), VerticalAlignment = VerticalAlignment.Center };
                refresh = handle.NotifyExternalChanged;
            }
            else
            {
                var text = new TextBlock
                {
                    VerticalAlignment = VerticalAlignment.Center,
                    Margin = new Thickness(6, 0),
                    Opacity = 0.75,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                };
                refresh = () => text.Text = PropertyMatrixSchema.Summarize(schema.Registry, property.Type, handle.Get());
                refresh();
                cell = text;
            }

            cell.AttachedToVisualTree += (_, _) =>
            {
                row.ValuesChanged += refresh;
                refresh();
            };
            cell.DetachedFromVisualTree += (_, _) => row.ValuesChanged -= refresh;
            return cell;
        }

        // ===== 選択 → 詳細パネル =====

        private void SyncSelection()
        {
            var rows = new List<PropertyMatrixRow>();
            if (Source?.RowSelection is { } selection)
            {
                foreach (PropertyMatrixRow? row in selection.SelectedItems)
                {
                    if (row != null)
                    {
                        rows.Add(row);
                    }
                }
            }
            SelectedRows = rows;
            OnPropertyChanged(nameof(SelectedRows));
            Details?.SetObjects(rows.Select(r => (r.Class, (IPropertyTarget)r.Target)).ToList());
            SelectedDirtyCount = rows.Count(r => r.IsDirty);
            OpenSelectedCommand.NotifyCanExecuteChanged();
            if (rows.Count > 0)
            {
                Status = rows.Count == 1 ? $"Selected: {rows[0].VirtualPath}" : $"{rows.Count} selected";
            }
        }

        /// <summary>詳細パネルで編集された(N 対象へ書いた)。書き先の全行を dirty にし、セルを再読込する。</summary>
        private void OnDetailsValueChanged()
        {
            foreach (PropertyMatrixRow row in SelectedRows)
            {
                _assets.MarkDirty(row.AssetId);
                row.RaiseValuesChanged();
            }
        }

        /// <summary>行の値が変わった(セル編集/他エディタ/Undo)。選択中なら詳細パネルの表示も追従させる。</summary>
        private void OnRowValuesChanged(PropertyMatrixRow row)
        {
            if (SelectedRows.Contains(row))
            {
                Details?.RefreshValues();
            }
        }

        /// <summary>Undo/Redo 後の再表示(セル + 詳細)。</summary>
        private void RefreshAllRows()
        {
            foreach (PropertyMatrixRow row in _allRows)
            {
                row.RaiseValuesChanged();
            }
            Details?.RefreshValues();
        }

        // ===== dirty / 保存 =====

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            void Apply()
            {
                foreach (PropertyMatrixRow row in _allRows)
                {
                    if (row.AssetId == change.Id)
                    {
                        row.IsDirty = change.IsDirty;
                    }
                }
                UpdateDirtyCount();
            }
            if (Dispatcher.UIThread.CheckAccess())
            {
                Apply();
            }
            else
            {
                Dispatcher.UIThread.Post(Apply);
            }
        }

        private void UpdateDirtyCount()
        {
            DirtyCount = _allRows.Count(r => r.IsDirty);
            SelectedDirtyCount = SelectedRows.Count(r => r.IsDirty);
        }

        private bool CanSaveAll() => DirtyCount > 0;

        private bool CanSaveSelected() => SelectedDirtyCount > 0;

        [RelayCommand(CanExecute = nameof(CanSaveAll))]
        private Task SaveAllAsync() => SaveRowsAsync(_allRows.Where(r => r.IsDirty).ToList());

        [RelayCommand(CanExecute = nameof(CanSaveSelected))]
        private Task SaveSelectedAsync() => SaveRowsAsync(SelectedRows.Where(r => r.IsDirty).ToList());

        private async Task SaveRowsAsync(IReadOnlyList<PropertyMatrixRow> rows)
        {
            int saved = 0;
            foreach (PropertyMatrixRow row in rows)
            {
                try
                {
                    await _assets.SaveAsync(row.Asset);
                    saved++;
                }
                catch (Exception ex)
                {
                    Status = $"Save failed for {row.Name}: {ex.Message}";
                    return;
                }
            }
            Status = $"Saved {saved} asset(s)";
        }

        // ===== Undo / Redo / 開く =====

        private bool CanUndoEdit() => Undo.CanUndo;

        private bool CanRedoEdit() => Undo.CanRedo;

        [RelayCommand(CanExecute = nameof(CanUndoEdit))]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand(CanExecute = nameof(CanRedoEdit))]
        private void RedoEdit() => Undo.Redo();

        private bool CanOpenSelected() => SelectedRows.Count > 0 && _editorService != null;

        /// <summary>選択行のアセットをそれぞれの型別エディタで開く(Enter / ダブルクリック)。</summary>
        [RelayCommand(CanExecute = nameof(CanOpenSelected))]
        private async Task OpenSelectedAsync()
        {
            foreach (PropertyMatrixRow row in SelectedRows.ToArray())
            {
                await OpenAssetAsync(row);
            }
        }

        private Task OpenAssetAsync(PropertyMatrixRow row)
        {
            if (_editorService == null)
            {
                return Task.CompletedTask;
            }
            return _editorService.OpenAssetAsync(new AssetEditorRequest
            {
                VirtualPath = row.VirtualPath,
                AssetId = row.AssetId,
                Extension = Path.GetExtension(row.VirtualPath).ToLowerInvariant(),
                AssetType = row.Asset.GetType(),
            });
        }

        // ===== 後始末 =====

        private void DetachRows()
        {
            foreach (PropertyMatrixRow row in _allRows)
            {
                row.Detach();
            }
        }

        public void Dispose()
        {
            if (_disposed)
            {
                return;
            }
            _disposed = true;
            _assets.DirtyChanged -= OnDirtyChanged;
            DetachRows();
            Details?.Dispose();
        }
    }
}
