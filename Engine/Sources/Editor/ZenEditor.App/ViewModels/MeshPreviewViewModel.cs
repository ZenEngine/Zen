using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Threading;
using ZenEditor.App.Plugins.Contributions;
using ZenEditor.UI;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.App.Viewport;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.Reflection.Config;

namespace ZenEditor.App.ViewModels
{
    /// <summary>プレビュー viewport の表示モード(ランタイム r.DebugView と同じ値を運ぶ)。</summary>
    public sealed record MeshPreviewViewMode(string Label, int Value)
    {
        public override string ToString() => Label;
    }

    /// <summary>
    /// アセットプレビューウィンドウ **1 枚ぶん**の VM(窓ごとに 1 インスタンス。UE の各アセットエディタ相当)。
    ///  1. ホスト(<see cref="ExternalHwndHost"/>)を SessionId で <see cref="MeshPreviewService"/> へ登録
    ///  2. MaterialSlots 詳細パネル: 開いた StaticMeshAsset をロードし DetailPanel(NativeTarget
    ///     write-through)で編集 → **明示 Save**(dirty 表示 → Save 押下 → AssetManager.SaveAsync →
    ///     既存ホットリロードで再 cook されプレビューに反映)
    ///  3. viewport ツールバー: ViewMode / HDR 環境の切り替え(**この窓の SessionId 付きで** IPC 送信)
    /// </summary>
    public sealed partial class MeshPreviewViewModel : ObservableObject
    {
        private readonly RuntimeChannel _channel;
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IUndoService _undo;
        private readonly IClipboardService _clipboard;
        private readonly IPropertyEditorRegistry _propertyEditors; // アセットピッカー(検索付き)等の共有編集子
        private StaticMeshAsset? _asset;

        /// <summary>この窓のランタイムセッション ID(合成ルートが窓生成時に設定。IPC の宛先)。</summary>
        public ulong SessionId { get; set; }

        /// <summary>この窓の埋め込みホスト(View の AttachHost で捕捉。サービスが窓登録後に引く)。</summary>
        public ExternalHwndHost? Host { get; private set; }

        [ObservableProperty]
        public partial bool IsPlaceholderVisible { get; set; } = true;

        [ObservableProperty]
        public partial string PlaceholderText { get; set; } = "プレビュー起動中…";

        /// <summary>詳細パネル見出し(アセットファイル名)。</summary>
        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        /// <summary>未保存編集があるか(Save ボタンの活性と「●」表示)。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>MaterialSlots 等の詳細パネル(ロード完了時に差し替え)。</summary>
        [ObservableProperty]
        public partial Control? DetailsView { get; set; }

        [ObservableProperty]
        public partial MeshPreviewViewMode SelectedViewMode { get; set; }

        /// <summary>HDR 環境マップ表示(OFF = devsky)。ランタイム側にマップが無ければ実質 no-op。</summary>
        [ObservableProperty]
        public partial bool EnvironmentEnabled { get; set; } = true;

        /// <summary>
        /// 値はランタイム ViewMode(RenderViewSettings.h)と一致させること。
        /// enum には Unlit(1)/Wireframe(6)もあるが未実装のため UI には出さない(実装時に追加)。
        /// </summary>
        public IReadOnlyList<MeshPreviewViewMode> ViewModes { get; } = new[]
        {
            new MeshPreviewViewMode("Lit", 0),
            new MeshPreviewViewMode("Base Color", 2),
            new MeshPreviewViewMode("World Normal", 3),
            new MeshPreviewViewMode("Roughness", 4),
            new MeshPreviewViewMode("Metallic", 5),
        };

        public MeshPreviewViewModel(RuntimeChannel channel,
            IAssetManager assets, IAssetRegistry registry, IContentMount mount,
            IUndoService undo, IClipboardService clipboard, IPropertyEditorRegistry propertyEditors)
        {
            _propertyEditors = propertyEditors;
            _channel = channel;
            _assets = assets;
            _registry = registry;
            _mount = mount;
            _undo = undo;
            _clipboard = clipboard;
            SelectedViewMode = ViewModes[0];
            _assets.DirtyChanged += OnDirtyChanged; // 窓クローズで Detach 時に解除(VM は窓ごと=リーク防止)

            // メニューバー(中央 IMenuService から構築)。登録変化(プラグイン後着等)で再構築。
            _rebuildMenuBar = () => Dispatcher.UIThread.Post(BuildMenuBar);
            if (EditorUI.Menus is { } menuService)
            {
                menuService.Changed += _rebuildMenuBar;
            }
            BuildMenuBar();
        }

        // ===== メニューバー(中央レジストリ駆動。View は ItemsSource バインドのみ)=====

        private readonly Action _rebuildMenuBar;

        /// <summary>メニューバー項目(IMenuService の Build 結果。null = 本体未設定=非表示)。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<Control>? MenuBarItems { get; set; }

        /// <summary>
        /// メニューを再構築する。有効状態(生成中)・チェック状態(表示トグル)は文脈評価なので、
        /// 対応プロパティの変化時に呼び直して表示へ反映する(状態の真実はこの VM)。
        /// </summary>
        private void BuildMenuBar()
        {
            IMenuService? menus = EditorUI.Menus;
            if (menus == null)
            {
                MenuBarItems = null; // ヘッドレス等
                return;
            }
            var context = new CommandContext
            {
                Source = new MeshPreviewCommandContext(this),
                Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
            };
            List<MenuNode> top = menus.Build(MeshPreviewMenuContribution.MenuId, context)
                .Where(n => !n.IsSeparator) // バー直下に区切りは出さない(MainWindow と同じ)
                .ToList();
            MenuBarItems = AvaloniaMenuFactory.BuildItems(top);
        }

        partial void OnIsGeneratingCollisionChanged(bool value) => BuildMenuBar();

        // dirty バッジ同期(SaveAsync 完了で自動解除される。非 UI スレッドから来ることがある)。
        private void OnDirtyChanged(AssetDirtyChanged change) => Dispatcher.UIThread.Post(() =>
        {
            if (_asset != null && change.Id == _asset.AssetId)
            {
                IsDirty = change.IsDirty;
            }
        });

        /// <summary>窓クローズ時のクリーンアップ(サービスが呼ぶ)。購読を外してリークを防ぐ。</summary>
        public void Detach()
        {
            _assets.DirtyChanged -= OnDirtyChanged;
            if (EditorUI.Menus is { } menuService)
            {
                menuService.Changed -= _rebuildMenuBar;
            }
        }

        /// <summary>この窓に表示するアセットを設定する(サービスがダブルクリック時に呼ぶ)。詳細パネルを読む。</summary>
        public void ShowAsset(AssetId assetId) => Dispatcher.UIThread.Post(() => _ = LoadAssetAsync(assetId));

        public void AttachHost(ExternalHwndHost host)
        {
            Host = host; // サービスは窓登録後にこれを引く(登録順の競合を避ける)
            host.StateChanged += () =>
            {
                IsPlaceholderVisible = !host.IsEmbedded;
                if (!host.IsEmbedded)
                {
                    PlaceholderText = "プレビュー起動中…";
                }
            };
        }

        partial void OnSelectedViewModeChanged(MeshPreviewViewMode value)
        {
            if (value != null)
            {
                _ = _channel.SendConsoleCommandAsync($"preview.viewmode {SessionId:x} {value.Value}");
            }
        }

        partial void OnEnvironmentEnabledChanged(bool value)
        {
            _ = _channel.SendConsoleCommandAsync($"preview.env {SessionId:x} {(value ? 1 : 0)}");
            BuildMenuBar(); // 表示メニューのチェック状態を反映
        }

        /// <summary>内包コリジョン(凸包/トライメッシュ)のワイヤ表示(表示メニュー/ツールバーのトグル)。</summary>
        [ObservableProperty]
        public partial bool CollisionVisible { get; set; }

        partial void OnCollisionVisibleChanged(bool value)
        {
            _ = _channel.SendConsoleCommandAsync($"preview.collision {SessionId:x} {(value ? 1 : 0)}");
            BuildMenuBar(); // 表示メニューのチェック状態を反映
        }

        // ===== simple コリジョン(凸包)生成 =====

        /// <summary>凸包の状態表示(個数/生成中/エラー)。</summary>
        [ObservableProperty]
        public partial string CollisionStatus { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsGeneratingCollision { get; set; }

        private void UpdateCollisionStatus() => CollisionStatus = _asset == null
            ? string.Empty
            : _asset.CollisionHullPointCounts.Count > 0
                ? $"凸包: {_asset.CollisionHullPointCounts.Count} 個"
                : "凸包: 未生成(トライメッシュのみ)";

        /// <summary>単一凸包(即時・物理と同じハルビルダー)。大多数の小物の既定モード。</summary>
        [RelayCommand]
        private Task GenerateSingleHullAsync() => GenerateCollisionAsync(useDecomposition: false);

        /// <summary>CoACD 自動凸包分解(凹型向け・数秒〜)。Threshold 等は詳細パネルの Collision 設定。</summary>
        [RelayCommand]
        private Task GenerateAutoConvexAsync() => GenerateCollisionAsync(useDecomposition: true);

        /// <summary>凸包生成(バックグラウンド実行)。結果は UI スレッドでアセットへ反映し dirty に。</summary>
        private async Task GenerateCollisionAsync(bool useDecomposition)
        {
            StaticMeshAsset? asset = _asset;
            if (asset == null || IsGeneratingCollision)
            {
                return;
            }
            if (!_registry.TryGetAsset(asset.AssetId, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath) || string.IsNullOrEmpty(realPath))
            {
                CollisionStatus = "アセットパスを解決できません";
                return;
            }
            IsGeneratingCollision = true;
            CollisionStatus = useDecomposition ? "凸包を生成中…(CoACD 分解)" : "凸包を生成中…";
            float threshold = asset.CollisionThreshold;
            int maxHulls = asset.CollisionMaxHulls;
            int vertexLimit = asset.CollisionHullVertexLimit;
            (StaticMeshCollisionTools.ConvexHullResult? result, string? error) = await Task.Run(() =>
            {
                StaticMeshCollisionTools.TryGenerate(realPath, useDecomposition, threshold, maxHulls, vertexLimit,
                    out StaticMeshCollisionTools.ConvexHullResult? generated, out string? generateError);
                return (generated, generateError);
            });
            IsGeneratingCollision = false;
            if (result == null)
            {
                CollisionStatus = error ?? "凸包生成に失敗しました";
                return;
            }
            StaticMeshCollisionTools.Apply(asset, result);
            _assets.MarkDirty(asset.AssetId);
            UpdateCollisionStatus();
            CollisionStatus += "(未保存 — Save で確定)";

            // 生成結果は cook を待たず即時表示する(オーバーライド送信+表示トグル ON)。
            // 保存→再 cook のリロードでランタイムがオーバーライドを破棄し cooked 表示へ戻る。
            _ = _channel.SendMeshPreviewCollisionAsync(SessionId,
                result.Points, result.HullPointCounts, result.Indices, result.HullIndexCounts);
            CollisionVisible = true; // 既に ON なら変化なし(オーバーライドだけ差し替わる)
        }

        /// <summary>生成済み凸包を破棄(complex トライメッシュのみに戻す)。</summary>
        [RelayCommand]
        private void ClearCollision()
        {
            if (_asset == null || _asset.CollisionHullPointCounts.Count == 0)
            {
                return;
            }
            StaticMeshCollisionTools.ClearConvexHulls(_asset);
            _assets.MarkDirty(_asset.AssetId);
            UpdateCollisionStatus();

            // 空オーバーライド = 「コリジョン無し」を即時表示(cooked の旧凸包が見え続けるのを防ぐ)。
            _ = _channel.SendMeshPreviewCollisionAsync(SessionId,
                Array.Empty<float>(), Array.Empty<uint>(), Array.Empty<uint>(), Array.Empty<uint>());
        }

        /// <summary>明示保存(dirty → Save 押下 → 既存ホットリロードで再 cook されプレビューへ反映)。</summary>
        [RelayCommand]
        private async Task SaveAsync()
        {
            if (_asset != null && _asset.AssetId.IsValid)
            {
                await _assets.SaveAsync(_asset);
            }
        }

        private async Task LoadAssetAsync(AssetId assetId)
        {
            AssetHandle<StaticMeshAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<StaticMeshAsset>(assetId));
            if (!_assets.TryGet(handle, out StaticMeshAsset asset))
            {
                // 旧形式(未 migration)や型不一致。プレビュー表示自体は従来どおり動く。
                _asset = null;
                AssetTitle = string.Empty;
                DetailsView = null;
                IsDirty = false;
                return;
            }

            _asset = asset;
            AssetTitle = _registry.TryGetAsset(assetId, out AssetRecord record)
                ? Path.GetFileNameWithoutExtension(record.Path)
                : asset.Name;
            IsDirty = _assets.IsDirty(assetId);

            // MaterialSlots 詳細(TextureAssetEditorWindow と同じ構成)。NativeTarget = write-through。
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(StaticMeshAsset));
            // 共有編集子レジストリを渡す(渡さないと空レジストリにフォールバックし、
            // AssetId<T> がアセットピッカー(検索付き)にならず素の文字列編集になる)。
            var details = new DetailPanelViewModel(_undo, schema.Registry, new SelectionService(), _clipboard,
                editors: _propertyEditors);
            details.SetObject(schema.Root, new NativeTarget(asset));
            // List<StaticMaterialSlot> の要素編集は Asset.PropertyChanged を経由しない(自動 dirty が
            // 効かない)ため、パネルの編集通知から明示的に dirty を立てる(保存は Save ボタン)。
            details.ValueChanged += () =>
            {
                if (_asset != null && _asset.AssetId.IsValid)
                {
                    _assets.MarkDirty(_asset.AssetId);
                }
            };
            DetailsView = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = details };
            UpdateCollisionStatus();
        }
    }
}
