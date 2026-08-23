using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI.Services;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// アセット参照プロパティ(値=参照先アセットの Guid 文字列)を編集するカスタム DetailPanel 編集子。
    /// 参照先の型制約は2 経路:
    ///   Type.ResourceTypeId … wire 型 ID(C++ reflection の <c>ResourceRef</c>=<c>TResourcePtr&lt;T&gt;</c> 経路。
    ///                          型自身が運ぶため**配列要素でもそのまま効く**。
    ///                          <see cref="IAssetTypeRegistry.TryGetTypeByWireId"/> で CLR 型へ解決)。
    ///   meta["AssetType"]   … CLR FullName(C# <c>[Config]</c> の <c>AssetId&lt;T&gt;</c> 経路)。
    /// <see cref="PropertyEditorRegistry.RegisterEditor"/> の拡張点から差す(基盤は AssetId を知らない)。候補は
    /// <see cref="IAssetRegistry"/> の索引から <see cref="AssetRecord"/> を直接引き、参照先型へ代入可能なものへ絞る。
    ///
    /// サムネイル: <see cref="IThumbnailService"/>(アプリ共有 LRU)があれば、現在値とピッカー候補の両方に
    /// .znasset の Thumbnail を表示する。候補リストは ContentBrowser と同じ「バインド時に遅延ロード」
    /// (<see cref="CandidateItem.Thumbnail"/> の getter が起動)で、仮想化により可視分しかデコードしない。
    ///
    /// 構築は composition root(DetailPanelModule の DI singleton)に一元化する。窓系エディタ
    /// (Prefab / Material)もこの 1 個を注入で受け取る — 呼び出し側での <c>new</c>(サービス欠け)は
    /// 「Show in Content Browser が静かに消える」事故の温床なので、production コードでは禁止。
    /// ctor に既定引数を置かないのも同じ理由(末尾引数の書き忘れ=無言のサービス欠けを許さない)。
    /// null を渡してよいのはテスト(ヘッドレス)だけで、その場合も**全引数を明示**する。
    /// </summary>
    public sealed class AssetReferencePropertyEditor
    {
        private const double EditorHeight = 22;
        private const double PreviewThumbSize = 64; // 行左の大サムネ寸法(詳細パネルの参照ウィジェット)
        private const double ListThumbSize = 24;    // ピッカー候補のサムネ寸法
        private readonly IAssetRegistry? _registry;
        private readonly IAssetTypeRegistry? _types;
        private readonly IContentBrowserNavigator? _navigator;
        private readonly IThumbnailService? _thumbnails;
        private readonly ZenEditor.Extensibility.IAssetEditorService? _assetEditors;
        private readonly ILogService? _log;

        public AssetReferencePropertyEditor(
            IAssetRegistry? registry, IAssetTypeRegistry? types, IContentBrowserNavigator? navigator,
            IThumbnailService? thumbnails, ZenEditor.Extensibility.IAssetEditorService? assetEditors,
            ILogService? log)
        {
            _registry = registry;
            _types = types;
            _navigator = navigator;
            _thumbnails = thumbnails;
            _assetEditors = assetEditors;
            _log = log;
        }

        /// <summary>ピッカー候補 1 件。サムネは初回バインド時に遅延ロード(可視分だけデコード)。</summary>
        private sealed class CandidateItem : INotifyPropertyChanged
        {
            private readonly IThumbnailService? _thumbnails;
            private Bitmap? _thumbnail;
            private bool _loading;

            public CandidateItem(string name, AssetRecord? record, IThumbnailService? thumbnails)
            {
                Name = name;
                Record = record;
                _thumbnails = thumbnails;
            }

            public string Name { get; }

            /// <summary>参照先(null = "(None)" 行)。</summary>
            public AssetRecord? Record { get; }

            /// <summary>
            /// サムネイル。getter がロードを起動する(バインド評価=コンテナ実体化時なので、
            /// 仮想化リストでは可視分しか走らない。ContentBrowser の AssetViewItem と同じ流儀)。
            /// </summary>
            public Bitmap? Thumbnail
            {
                get
                {
                    if (_thumbnail == null && !_loading && _thumbnails != null && Record is { } record)
                    {
                        _loading = true;
                        _ = _thumbnails.GetAsync(record.AssetId).ContinueWith(task =>
                        {
                            if (task.Status == TaskStatus.RanToCompletion && task.Result is { } bitmap)
                            {
                                Dispatcher.UIThread.Post(() =>
                                {
                                    _thumbnail = bitmap;
                                    PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Thumbnail)));
                                    PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(HasThumbnail)));
                                });
                            }
                        });
                    }
                    return _thumbnail;
                }
            }

            /// <summary>サムネ有無(無ければ <see cref="Glyph"/> フォールバック。ContentBrowser と同じ)。</summary>
            public bool HasThumbnail => _thumbnail != null;

            /// <summary>サムネが無いときのフォールバックグリフ("(None)" 行は空=アイコン無し)。</summary>
            public string Glyph => Record != null ? "📄" : string.Empty;

            public event PropertyChangedEventHandler? PropertyChanged;
        }

        /// <summary>アセット参照プロパティなら編集子を返す。それ以外は null(組み込みへ委ねる)。</summary>
        public Control? Create(PropertyHandle h)
        {
            // 型の ResourceTypeId(reflection 経路)か meta["AssetType"](C# Config 経路)があればアセット参照。
            string? fullName = h.Desc.GetMeta("AssetType");
            uint resourceTypeId = h.Desc.Type.ResourceTypeId;
            if (fullName == null && resourceTypeId == 0)
            {
                return null;
            }
            // 型制約の解決。isTyped(型指定あり)なのに target が解決できない場合は fail-closed
            // (候補ゼロ)— 任意型へ黙って落とすと「Material 欄にテクスチャが出る」事故になる。
            // 無印 AssetId(meta AssetType="")だけが意図した任意型。
            bool isTyped = !string.IsNullOrEmpty(fullName) || resourceTypeId != 0;
            Type? target = ResolveTarget(fullName, resourceTypeId);

            var label = new TextBlock
            {
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis,
            };
            // 行左の大サムネ(詳細パネルの参照ウィジェット)。ContentBrowser のタイルと同じ
            // 「サムネがあればサムネ、無ければグリフ 📄」。None(参照なし)は空枠。
            var previewThumb = new Avalonia.Controls.Image
            {
                Stretch = Stretch.UniformToFill,
                IsVisible = false,
            };
            var previewGlyph = new TextBlock
            {
                Text = "📄",
                FontSize = 28,
                HorizontalAlignment = HorizontalAlignment.Center,
                VerticalAlignment = VerticalAlignment.Center,
                IsVisible = false,
            };
            var previewPanel = new Panel();
            previewPanel.Children.Add(previewGlyph);
            previewPanel.Children.Add(previewThumb);
            var previewBorder = new Border
            {
                Width = PreviewThumbSize,
                Height = PreviewThumbSize,
                Background = new SolidColorBrush(Color.Parse("#262B30")),
                BorderBrush = new SolidColorBrush(Color.Parse("#4D555C")),
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(3),
                ClipToBounds = true,
                VerticalAlignment = VerticalAlignment.Center,
                Child = previewPanel,
            };
            // サムネイルのダブルクリック = 参照先アセットのエディタを開く(コンテンツブラウザの
            // ダブルクリックと同じ IAssetEditorService 経路 = 既存エディタの前面化・型別振り分けも同一挙動)。
            if (_assetEditors != null && _registry != null)
            {
                previewBorder.Cursor = new Avalonia.Input.Cursor(Avalonia.Input.StandardCursorType.Hand);
                ToolTip.SetTip(previewBorder, "ダブルクリックでエディタを開く");
                previewBorder.DoubleTapped += async (_, _) =>
                {
                    if (!AssetId.TryParse(h.GetString(), out AssetId id) || !id.IsValid
                        || !_registry.TryGetAsset(id, out AssetRecord rec))
                    {
                        return; // None(参照なし)や未登録アセットは何もしない
                    }
                    Type? assetType = null;
                    _types?.TryGetTypeByWireId(rec.TypeId, out assetType);
                    try
                    {
                        await _assetEditors.OpenAssetAsync(new ZenEditor.Extensibility.AssetEditorRequest
                        {
                            VirtualPath = rec.Path,
                            AssetId = rec.AssetId,
                            Extension = Path.GetExtension(rec.Path).ToLowerInvariant(),
                            AssetType = assetType,
                        });
                    }
                    catch (Exception e)
                    {
                        // 「ダブルクリックしたのに何も起きない」を黙らせない(ContentBrowser と同じ方針)。
                        _log?.Log(LogLevel.Error, $"アセットを開けませんでした: {rec.Path} — {e}", "DetailPanel");
                    }
                };
            }

            AssetId displayedId = default; // 表示中の参照(Invalidated の照合先。None は無効 id)

            void RefreshLabel()
            {
                string current = h.GetString();
                bool resolved = AssetId.TryParse(current, out AssetId id) && id.IsValid;
                displayedId = resolved ? id : default;
                label.Text = resolved
                    ? (_registry != null && _registry.TryGetAsset(id, out AssetRecord rec) ? NameOf(rec.Path) : current)
                    : "None";

                // まずグリフ。サムネは背景デコード → UI スレッドで差し替え(ContentBrowser と同じ遷移)。
                // 完了時に値が変わっていたら破棄(古い絵を出さない)。
                previewThumb.Source = null;
                previewThumb.IsVisible = false;
                previewGlyph.IsVisible = resolved;
                if (resolved && _thumbnails != null)
                {
                    Task<Bitmap?> pending = _thumbnails.GetAsync(id);
                    if (pending.IsCompletedSuccessfully)
                    {
                        // キャッシュ済みは同期表示。詳細パネルはランタイム編集ストリーム(ギズモドラッグ等)の
                        // たびに全再構築されるため、非同期経由だと毎 tick グリフ→サムネのフリッカーになる。
                        if (pending.Result is { } cached)
                        {
                            previewThumb.Source = cached;
                            previewThumb.IsVisible = true;
                            previewGlyph.IsVisible = false;
                        }
                        return;
                    }
                    _ = pending.ContinueWith(task =>
                    {
                        if (task.Status == TaskStatus.RanToCompletion && task.Result is { } bitmap)
                        {
                            Dispatcher.UIThread.Post(() =>
                            {
                                if (AssetId.TryParse(h.GetString(), out AssetId now) && now == id)
                                {
                                    previewThumb.Source = bitmap;
                                    previewThumb.IsVisible = true;
                                    previewGlyph.IsVisible = false;
                                }
                            });
                        }
                    });
                }
            }
            RefreshLabel();

            var search = new TextBox
            {
                Watermark = "検索…",
                MinWidth = 220,
                Margin = new Thickness(0, 0, 0, 4),
            };
            var list = new ListBox
            {
                MaxHeight = 260,
                MinWidth = 220,
                ItemTemplate = BuildCandidateTemplate(),
            };
            var flyout = new Flyout();

            var items = new List<AssetRecord>();

            void Populate(string filter)
            {
                IEnumerable<AssetRecord> q = items;
                if (!string.IsNullOrWhiteSpace(filter))
                {
                    q = q.Where(r => r.Path.Contains(filter, StringComparison.OrdinalIgnoreCase));
                }
                var display = new List<CandidateItem> { new("(None)", null, _thumbnails) }; // 先頭はクリア。
                display.AddRange(q.Select(r => new CandidateItem(NameOf(r.Path), r, _thumbnails)));
                list.ItemsSource = display;
            }

            search.TextChanged += (_, _) => Populate(search.Text ?? string.Empty);

            list.SelectionChanged += (_, _) =>
            {
                if (list.SelectedItem is not CandidateItem selected)
                {
                    return;
                }
                h.SetString(selected.Record?.AssetId.ToString() ?? string.Empty); // Record 無し = None = クリア
                RefreshLabel();
                flyout.Hide();
            };

            var content = new StackPanel { Margin = new Thickness(6) };
            content.Children.Add(search);
            content.Children.Add(list);
            flyout.Content = content;

            // ドロップダウン(名前 + シェブロン)。クリックで検索付き候補フライアウトを開く。
            var chevron = new TextBlock
            {
                // Segoe Fluent: ChevronDown。私用領域文字はエディタ/ツールで不可視のため、
                // 生文字ではなくエスケープで書く(消失事故防止)。
                Text = "",
                FontFamily = new FontFamily("Segoe Fluent Icons,Segoe MDL2 Assets"),
                FontSize = 10,
                Margin = new Thickness(6, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            var value = new DockPanel();
            DockPanel.SetDock(chevron, Dock.Right);
            value.Children.Add(chevron);
            value.Children.Add(label); // 残り幅を占める

            var button = new Button
            {
                Content = value,
                HorizontalAlignment = HorizontalAlignment.Stretch,
                HorizontalContentAlignment = HorizontalAlignment.Stretch,
                MinHeight = EditorHeight,
                MinWidth = 180,
                MaxWidth = 320,
                Padding = new Thickness(6, 0),
                Flyout = flyout,
            };
            // 開くたびに候補を取り直す(インポート等で増減するため)。
            button.Click += (_, _) =>
            {
                items.Clear();
                if (!isTyped || target != null) // 型指定ありで未解決なら候補ゼロ(fail-closed)
                {
                    items.AddRange(ListCandidates(target));
                }
                search.Text = string.Empty;
                Populate(string.Empty);
            };
            h.Changed += RefreshLabel;         // 自編集/Undo に追従
            h.ExternalChanged += RefreshLabel; // 外部(document 経由)変更に追従。キャッシュ済みなら同期表示

            // 右側 = ドロップダウン + その下の小ボタン列(Show in Content Browser 等の行内操作)。
            var right = new StackPanel
            {
                Margin = new Thickness(8, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
                Spacing = 4,
            };
            right.Children.Add(button);

            // 全体 = 左に大サムネイル、右に操作列(詳細パネルのアセット参照ウィジェット)。
            var root = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*") };
            Grid.SetColumn(previewBorder, 0);
            Grid.SetColumn(right, 1);
            root.Children.Add(previewBorder);
            root.Children.Add(right);

            // 再インポート等のサムネ無効化に追従(表示中の id だけ取り直す)。アプリ寿命のサービス
            // イベントに行寿命のハンドラをぶら下げるため、購読はビジュアルツリーへの着脱に合わせる。
            if (_thumbnails != null)
            {
                Action<AssetId> onInvalidated = id => Dispatcher.UIThread.Post(() =>
                {
                    if (displayedId.IsValid && id == displayedId)
                    {
                        RefreshLabel();
                    }
                });
                root.AttachedToVisualTree += (_, _) => _thumbnails.Invalidated += onInvalidated;
                root.DetachedFromVisualTree += (_, _) => _thumbnails.Invalidated -= onInvalidated;
            }

            // 「コンテンツブラウザで表示」ボタン。production では composition root(DI)が navigator を
            // 必ず供給する — null になるのは null を明示したヘッドレステストだけ(その場合ボタン無し)。
            if (_navigator == null || _registry == null)
            {
                return root;
            }
            var locate = new Button
            {
                Content = new TextBlock
                {
                    // Segoe Fluent: Search(コンテンツブラウザで探して表示)。
                    // 私用領域文字はエディタ/ツールで不可視のため、生文字ではなくエスケープで書く(消失事故防止)。
                    Text = "",
                    FontFamily = new FontFamily("Segoe Fluent Icons,Segoe MDL2 Assets"),
                },
                MinHeight = EditorHeight,
                Padding = new Thickness(6, 0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            ToolTip.SetTip(locate, "コンテンツブラウザで表示");
            locate.Click += (_, _) =>
            {
                if (AssetId.TryParse(h.GetString(), out AssetId id) && id.IsValid
                    && _registry.TryGetAsset(id, out AssetRecord rec))
                {
                    _navigator.RevealAsset(rec.Path);
                    // Prefab/Material 等の別窓から呼ばれたとき、メイン窓が背後だと遷移が見えない。
                    // コンテンツブラウザを載せたメイン窓を前面へ。
                    (Application.Current?.ApplicationLifetime
                        as Avalonia.Controls.ApplicationLifetimes.IClassicDesktopStyleApplicationLifetime)
                        ?.MainWindow?.Activate();
                }
            };

            // 小ボタン列(ドロップダウンの下)。今は Show in Content Browser のみだが、行内操作の増設先。
            var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 2 };
            actions.Children.Add(locate);
            right.Children.Add(actions);
            return root;
        }

        /// <summary>
        /// 候補行 = アイコン + 名前。アイコンは ContentBrowser のタイルと同じ
        /// 「サムネがあればサムネ、無ければグリフ 📄」。コンテナ再利用でも Thumbnail バインドの
        /// 再評価がロードを起動する。
        /// </summary>
        private static IDataTemplate BuildCandidateTemplate() =>
            new FuncDataTemplate<CandidateItem>((_, _) =>
            {
                var icon = new Panel
                {
                    Width = ListThumbSize,
                    Height = ListThumbSize,
                    Margin = new Thickness(0, 0, 6, 0),
                    VerticalAlignment = VerticalAlignment.Center,
                };
                var glyph = new TextBlock
                {
                    FontSize = ListThumbSize - 6,
                    HorizontalAlignment = HorizontalAlignment.Center,
                    VerticalAlignment = VerticalAlignment.Center,
                };
                glyph.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Glyph)));
                glyph.Bind(Visual.IsVisibleProperty,
                    new Avalonia.Data.Binding(nameof(CandidateItem.HasThumbnail)) { Converter = Avalonia.Data.Converters.BoolConverters.Not });
                var thumb = new Avalonia.Controls.Image { Stretch = Stretch.UniformToFill };
                thumb.Bind(Avalonia.Controls.Image.SourceProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Thumbnail)));
                thumb.Bind(Visual.IsVisibleProperty, new Avalonia.Data.Binding(nameof(CandidateItem.HasThumbnail)));
                icon.Children.Add(glyph);
                icon.Children.Add(thumb);

                var name = new TextBlock
                {
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                };
                name.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Name)));

                var row = new StackPanel { Orientation = Orientation.Horizontal };
                row.Children.Add(icon);
                row.Children.Add(name);
                return row;
            });

        // 参照先型に代入可能なアセットを索引から列挙し、ファイル名順に並べる(target==null は任意型)。
        private IReadOnlyList<AssetRecord> ListCandidates(Type? target)
        {
            if (_registry == null)
            {
                return Array.Empty<AssetRecord>();
            }
            var result = new List<AssetRecord>();
            foreach (AssetRecord r in _registry.Enumerate())
            {
                if (target != null)
                {
                    // 型が解決でき、かつ target に代入可能でなければ除外(未登録型は保守的に除外)。
                    if (_types == null || !_types.TryGetTypeByWireId(r.TypeId, out Type? clr) || clr == null
                        || !target.IsAssignableFrom(clr))
                    {
                        continue;
                    }
                }
                result.Add(r);
            }
            result.Sort((a, b) => string.Compare(NameOf(a.Path), NameOf(b.Path), StringComparison.OrdinalIgnoreCase));
            return result;
        }

        private static string NameOf(string virtualPath) => Path.GetFileNameWithoutExtension(virtualPath);

        // 参照先型を CLR 型へ。FullName 優先、無ければ wire id で解決。どちらも IAssetTypeRegistry
        // (各モジュールが登録した CLR 型の単一真実)を引く — Assembly.GetType は Core アセンブリしか
        // 見えず、MaterialAsset 等の別アセンブリ型が解決不能=任意型へ落ちる事故があった。
        // 戻り null = 解決不能(型指定の有無は呼び出し側 isTyped が判断する)。
        private Type? ResolveTarget(string? fullName, uint resourceTypeId)
        {
            if (!string.IsNullOrEmpty(fullName))
            {
                if (_types != null)
                {
                    foreach (AssetTypeDescriptor descriptor in _types.Types)
                    {
                        if (descriptor.Type.FullName == fullName)
                        {
                            return descriptor.Type;
                        }
                    }
                }
                // 未登録型(テスト等)への保険。Core アセンブリ内ならこれで引ける。
                return typeof(Asset).Assembly.GetType(fullName);
            }
            if (resourceTypeId != 0
                && _types != null && _types.TryGetTypeByWireId(resourceTypeId, out Type? t))
            {
                return t;
            }
            return null;
        }
    }
}
