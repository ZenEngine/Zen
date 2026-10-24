using System;
using System.IO;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.AssetTools;
using ZenEditor.AssetTools.Controls;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// アセット参照プロパティ(値=参照先アセットの Guid 文字列)を編集するカスタム DetailPanel 編集子。
    /// 参照先の型制約は2 経路:
    ///   Type.ResourceTypeId … wire 型 ID(C++ reflection の <c>ResourceRef</c>=<c>TResourcePtr&lt;T&gt;</c> 経路。
    ///                          型自身が運ぶため**配列要素でもそのまま効く**。
    ///                          <see cref="IAssetTypeRegistry.TryGetTypeByWireId"/> で CLR 型へ解決)。
    ///   meta["AssetType"]   … CLR FullName(C# <c>[Config]</c> の <c>AssetId&lt;T&gt;</c> 経路)。
    /// <see cref="PropertyEditorRegistry.RegisterEditor"/> の拡張点から差す(基盤は AssetId を知らない)。
    ///
    /// ピッカー本体(検索フライアウト・候補サムネ)は共有の <see cref="AssetPickerButton"/>。ここは
    /// 型制約を <see cref="AssetPickerButton.Filter"/> 述語に落とし、<see cref="PropertyHandle"/>(文字列値)との
    /// 双方向同期・行左の大サムネ(ダブルクリックでエディタ)・ドロップ受付・Show in Content Browser を足す。
    ///
    /// 構築は composition root(DetailPanelModule の DI singleton)に一元化する。窓系エディタ
    /// (Prefab / Material)もこの 1 個を注入で受け取る — 呼び出し側での <c>new</c>(サービス欠け)は
    /// 「Show in Content Browser が静かに消える」事故の温床なので、production コードでは禁止。
    /// ctor に既定引数を置かないのも同じ理由(末尾引数の書き忘れ=無言のサービス欠けを許さない)。
    /// null を渡してよいのはテスト(ヘッドレス)だけで、その場合も**全引数を明示**する。
    /// </summary>
    internal sealed class AssetReferencePropertyEditor
    {
        private const double EditorHeight = 22;
        private const double PreviewThumbSize = 48; // 行左の大サムネ寸法(右列=ドロップダウン 22 + 間隔 4 + 小ボタン列 22 ≒ 48 に揃える)
        private static readonly IBrush DropHighlightBrush = new SolidColorBrush(Color.Parse("#554FA3FF"));       // D&D 受け入れ可のオーバーレイ塗り(サムネの上にも掛かる)
        private static readonly IBrush DropHighlightBorderBrush = new SolidColorBrush(Color.Parse("#FF4FA3FF")); // 同・枠
        private readonly IAssetRegistry? _registry;
        private readonly IAssetTypeRegistry? _types;
        private readonly IContentBrowserNavigator? _navigator;
        private readonly IThumbnailService? _thumbnails;
        private readonly IThumbnailGenerationService? _thumbnailGeneration;
        private readonly ZenEditor.AssetTools.IAssetEditorService? _assetEditors;
        private readonly ILogService? _log;

        public AssetReferencePropertyEditor(
            IAssetRegistry? registry, IAssetTypeRegistry? types, IContentBrowserNavigator? navigator,
            IThumbnailService? thumbnails, IThumbnailGenerationService? thumbnailGeneration,
            ZenEditor.AssetTools.IAssetEditorService? assetEditors,
            ILogService? log)
        {
            _registry = registry;
            _types = types;
            _navigator = navigator;
            _thumbnails = thumbnails;
            _thumbnailGeneration = thumbnailGeneration;
            _assetEditors = assetEditors;
            _log = log;
        }

        /// <summary>アセット参照プロパティなら編集子を返す。それ以外は null(組み込みへ委ねる)。</summary>
        public Control? Create(PropertyHandle h)
        {
            // 型の ResourceTypeId(reflection 経路)か meta["AssetType"](C# Config 経路)があればアセット参照。
            string? fullName = h.Desc.GetMeta("AssetType");
            AssetTypeId resourceTypeId = h.Desc.Type.ResourceTypeId;
            if (fullName == null && !resourceTypeId.IsValid)
            {
                return null;
            }
            // 型制約の解決。isTyped(型指定あり)なのに target が解決できない場合は fail-closed
            // (候補ゼロ)— 任意型へ黙って落とすと「Material 欄にテクスチャが出る」事故になる。
            // 無印 AssetId(meta AssetType="")だけが意図した任意型。
            bool isTyped = !string.IsNullOrEmpty(fullName) || resourceTypeId.IsValid;
            Type? target = ResolveTarget(fullName, resourceTypeId);

            // 行左の大サムネ(詳細パネルの参照ウィジェット)= 共通の AssetThumbnail(画像/グリフ + 型識別バー)。
            // ロードとサムネ無効化への追従はウィジェットが持つ。None(参照なし)は空枠。
            var preview = new AssetThumbnail
            {
                ImageSize = PreviewThumbSize,
                TypeBarHeight = 3,
                Registry = _registry,
                Types = _types,
                Thumbnails = _thumbnails,
                // 参照欄に出た時点で未生成なら焼く(コンテンツブラウザのタイルと同じ自動要求)。
                // ここを差さないと「ブラウザで一度見たアセットだけ絵が出る」になる。
                Generation = _thumbnailGeneration,
                Stretch = Stretch.UniformToFill,
                ShowDirtyBadge = false,
            };
            var previewBorder = new Border
            {
                Width = PreviewThumbSize + 2,
                Background = new SolidColorBrush(Color.Parse("#262B30")),
                BorderBrush = new SolidColorBrush(Color.Parse("#4D555C")),
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(3),
                ClipToBounds = true,
                VerticalAlignment = VerticalAlignment.Center,
                Child = preview,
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
                        await _assetEditors.OpenAssetAsync(new ZenEditor.AssetTools.AssetEditorRequest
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

            // ドロップダウン = 共有ピッカー。型制約は述語に落とす(型指定ありで未解決なら常に false = fail-closed)。
            // 現在値の小サムネはボタン面に出さない(左の大サムネと二重になる)。
            var picker = new AssetPickerButton
            {
                Registry = _registry,
                Types = _types,
                Thumbnails = _thumbnails,
                Filter = record => IsCandidate(record.TypeId, target, isTyped),
                ShowValueThumbnail = false,
                MinHeight = EditorHeight,
                MinWidth = 180,
                MaxWidth = 320,
                // AssetPickerButton は既定 Stretch。MaxWidth で頭打ちになると Stretch 要素は余白の中央へ寄る
                // (パネルを広げるとドロップダウンだけ右へずれて見える)ので、下の小ボタン列と同じく左揃えにする。
                HorizontalAlignment = HorizontalAlignment.Left,
            };

            bool syncing = false;

            // 値(PropertyHandle の文字列)→ ピッカー表示 + 大サムネ。自編集/Undo/外部変更のすべてがここを通る。
            void Sync()
            {
                string current = h.GetString();
                bool resolved = AssetId.TryParse(current, out AssetId id) && id.IsValid;
                syncing = true;
                picker.SelectedId = resolved ? id : AssetId.Empty;
                syncing = false;

                // 大サムネは id を渡すだけ(ロード/無効化追従は AssetThumbnail)。None は空枠。
                preview.AssetId = resolved ? id : AssetId.Empty;
                // ホバーでアセットのパス(/Game/Hoge/Foo)。エディタを開けるならその案内も添える。
                string? tipPath = resolved && _registry != null && _registry.TryGetAsset(id, out AssetRecord rec)
                    ? AssetPickerButton.DisplayPathOf(rec.Path) : null;
                bool canOpen = _assetEditors != null && _registry != null;
                ToolTip.SetTip(previewBorder, tipPath != null
                    ? (canOpen ? tipPath + "\n(ダブルクリックでエディタを開く)" : tipPath)
                    : (canOpen ? "ダブルクリックでエディタを開く" : null));
            }
            Sync();

            // ピッカーでの選択 → 値へ書き戻す(Sync 中の再入は無視)。書き戻しは h.Changed を発火し Sync が走る。
            picker.PropertyChanged += (_, e) =>
            {
                if (e.Property == AssetPickerButton.SelectedIdProperty && !syncing)
                {
                    h.SetString(picker.SelectedId.IsValid ? picker.SelectedId.ToString() : string.Empty);
                    Sync();
                }
            };
            h.Changed += Sync;         // 自編集/Undo に追従
            h.ExternalChanged += Sync; // 外部(document 経由)変更に追従。キャッシュ済みなら同期表示

            // コンテンツブラウザからのドラッグ&ドロップで参照を差し替える(ドロップダウンと同じ型制約。
            // 型不一致は DragEffects=None で「置けない」カーソル)。複数ドラッグは先頭 1 件のみ採用。
            // 受け口はウィジェット全体(root = サムネ+名前+操作ボタンの矩形。UE の参照ウィジェット同様)。
            AssetRecord? ResolveDropCandidate(IDataObject data)
            {
                if (_registry == null || !data.Contains(AssetDragPayload.Format))
                {
                    return null;
                }
                foreach ((AssetId id, AssetTypeId typeId) in AssetDragPayload.Decode(data.Get(AssetDragPayload.Format) as string))
                {
                    if (!IsCandidate(typeId, target, isTyped) || !_registry.TryGetAsset(id, out AssetRecord rec))
                    {
                        return null;
                    }
                    return rec;
                }
                return null;
            }

            // 右側 = ドロップダウン + その下の小ボタン列(Show in Content Browser 等の行内操作)。
            var right = new StackPanel
            {
                Margin = new Thickness(8, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
                Spacing = 4,
            };
            right.Children.Add(picker);

            // 全体 = 左に大サムネイル、右に操作列(詳細パネルのアセット参照ウィジェット)。
            var root = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*") };
            Grid.SetColumn(previewBorder, 0);
            Grid.SetColumn(right, 1);
            root.Children.Add(previewBorder);
            root.Children.Add(right);
            // ドロップ受付 = ウィジェット全体(root の矩形)。判定/適用は IRowDropHandler に集約し
            // (テスト可能な継ぎ目)、root 自身の DragOver/Drop から呼ぶ。受け入れ可能な間は矩形を青枠で示す。
            IRowDropHandler dropHandler = RowDropTarget.Create(
                query: data => !data.Contains(AssetDragPayload.Format) ? DragDropEffects.None
                    : ResolveDropCandidate(data) != null ? DragDropEffects.Copy : DragDropEffects.None,
                drop: data =>
                {
                    if (ResolveDropCandidate(data) is not { } rec)
                    {
                        return data.Contains(AssetDragPayload.Format); // アセットドラッグは常に消費(型不一致は no-op)
                    }
                    h.SetString(rec.AssetId.ToString());
                    Sync();
                    return true;
                });
            RowDropTarget.SetHandler(root, dropHandler);
            DragDrop.SetAllowDrop(root, true);
            root.Background = Brushes.Transparent; // 矩形内の隙間(サムネとボタンの間など)もヒットさせる
            // 受け入れ可の表示はオーバーレイ(最前面・非ヒット)。背景色だとサムネ/ボタンに隠れて矩形が読めない。
            var dropOverlay = new Border
            {
                Background = DropHighlightBrush,
                BorderBrush = DropHighlightBorderBrush,
                BorderThickness = new Thickness(1),
                CornerRadius = new CornerRadius(3),
                IsHitTestVisible = false,
                IsVisible = false,
            };
            Grid.SetColumn(dropOverlay, 0);
            Grid.SetColumnSpan(dropOverlay, 2);
            root.Children.Add(dropOverlay); // 最後に追加 = 最前面
            root.AddHandler(DragDrop.DragOverEvent, (_, e) =>
            {
                if (!e.Data.Contains(AssetDragPayload.Format))
                {
                    return; // 行の並べ替え等、他人のドラッグには触らない
                }
                e.DragEffects = dropHandler.Query(e.Data);
                dropOverlay.IsVisible = e.DragEffects != DragDropEffects.None;
                e.Handled = true;
            });
            root.AddHandler(DragDrop.DragLeaveEvent, (_, _) => dropOverlay.IsVisible = false);
            root.AddHandler(DragDrop.DropEvent, (_, e) =>
            {
                dropOverlay.IsVisible = false;
                if (!e.Data.Contains(AssetDragPayload.Format))
                {
                    return;
                }
                e.Handled = dropHandler.Drop(e.Data);
            });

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
                    Text = "\uE721",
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
        /// wire 型 id が参照欄の型制約を満たすか。ピッカー候補(<see cref="AssetPickerButton.Filter"/>)と
        /// ドロップ受付が同じ規則を共有する: 型指定ありで未解決なら不可(fail-closed)、未登録型は保守的に除外。
        /// </summary>
        private bool IsCandidate(AssetTypeId typeId, Type? target, bool isTyped)
        {
            if (isTyped && target == null)
            {
                return false; // fail-closed
            }
            if (target == null)
            {
                return true;
            }
            return _types != null && _types.TryGetTypeByWireId(typeId, out Type? clr) && clr != null
                && target.IsAssignableFrom(clr);
        }

        // 参照先型を CLR 型へ。FullName 優先、無ければ wire id で解決。どちらも IAssetTypeRegistry
        // (各モジュールが登録した CLR 型の単一真実)を引く — Assembly.GetType は Core アセンブリしか
        // 見えず、MaterialAsset 等の別アセンブリ型が解決不能=任意型へ落ちる事故があった。
        // 戻り null = 解決不能(型指定の有無は呼び出し側 isTyped が判断する)。
        private Type? ResolveTarget(string? fullName, AssetTypeId resourceTypeId)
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
            if (resourceTypeId.IsValid
                && _types != null && _types.TryGetTypeByWireId(resourceTypeId, out Type? t))
            {
                return t;
            }
            return null;
        }
    }
}
