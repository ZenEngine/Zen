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
using ZenEditor.Ipc;
using ZenEditor.Reflection.Config;
using ZenEditor.Settings;
using ZenEditor.App.Config;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// アセットプレビューウィンドウ **1 枚ぶん**の VM(窓ごとに 1 インスタンス。UE の各アセットエディタ相当)。
    ///  1. ホスト(<see cref="ExternalHwndHost"/>)を SessionId で AssetPreviewService へ登録
    ///  2. MaterialSlots 詳細パネル: 開いた StaticMeshAsset をロードし DetailPanel(NativeTarget
    ///     write-through)で編集 → **明示 Save**(dirty 表示 → Save 押下 → AssetManager.SaveAsync →
    ///     既存ホットリロードで再 cook されプレビューに反映)
    ///  3. viewport ツールバー: ViewMode / HDR 環境の切り替え(**この窓の SessionId 付きで** IPC 送信)
    /// </summary>
    public sealed partial class MeshPreviewViewModel : ObservableObject, IEditorTabDocument
    {
        private readonly RuntimeChannel _channel;
        private readonly ZenEditor.RuntimePreview.IPreviewCommands _previewCommands;
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IUndoService _undo;
        private readonly IClipboardService _clipboard;
        private readonly IPropertyEditorRegistry _propertyEditors; // アセットピッカー(検索付き)等の共有編集子
        private readonly IConfigService _config;                     // 環境表示設定(PreviewEnvironmentSettings)の永続化
        private readonly ZenEditor.RuntimePreview.AssetPreviewService _preview; // Open 送信の契機(環境設定を後追い送信)
        private bool _suppressEnvironmentSave;                       // 設定読み込み中の再帰保存/送信ガード
        private StaticMeshAsset? _asset;
        private SkinnedMeshAsset? _skinnedAsset; // SkinnedMesh 表示中は _asset の代わりにこちら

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

        /// <summary>表示中アセットの id(シェルフの Browse = Show in Content Browser 用)。</summary>
        [ObservableProperty]
        public partial AssetId AssetId { get; set; }

        /// <summary>未保存編集があるか(Save ボタンの活性と「●」表示)。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>MaterialSlots 等の詳細パネル(ロード完了時に差し替え)。</summary>
        [ObservableProperty]
        public partial Control? DetailsView { get; set; }

        [ObservableProperty]
        public partial ZenEditor.RuntimePreview.PreviewViewMode SelectedViewMode { get; set; }

        /// <summary>HDR 環境マップ表示(OFF = 標準昼光)。ランタイム側にマップが無ければ実質 no-op。</summary>
        [ObservableProperty]
        public partial bool EnvironmentEnabled { get; set; } = true;

        /// <summary>プレビュー共通の表示モード(定義と値の対応は PreviewViewModes が単一の真実)。</summary>
        public IReadOnlyList<ZenEditor.RuntimePreview.PreviewViewMode> ViewModes { get; } =
            ZenEditor.RuntimePreview.PreviewViewModes.Standard;

        public MeshPreviewViewModel(RuntimeChannel channel,
            ZenEditor.RuntimePreview.IPreviewCommands previewCommands,
            IAssetManager assets, IAssetRegistry registry, IContentMount mount,
            IUndoService undo, IClipboardService clipboard, IPropertyEditorRegistry propertyEditors,
            IConfigService config, ZenEditor.RuntimePreview.AssetPreviewService preview)
        {
            _propertyEditors = propertyEditors;
            _config = config;
            _preview = preview;
            _channel = channel;
            _previewCommands = previewCommands;
            LoadEnvironmentSettings();
            _preview.SessionOpenSent += OnSessionOpenSent;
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

        // ===== タブ契約(IEditorTabDocument)。EditorTabWindow.Open(view, vm) が結線する =====

        /// <summary>タブ見出し(AssetTitle 連動。AssetTitle の PropertyChanged で追従される)。</summary>
        public string TabTitle =>
            string.IsNullOrEmpty(AssetTitle) ? "Mesh Preview" : AssetTitle; // タブ名はアセット名のみ

        System.Collections.IEnumerable? IEditorTabDocument.TabMenuItems => MenuBarItems;

        void IEditorTabDocument.OnTabClosed() => Detach();

        // ===== メニューバー(中央レジストリ駆動。View は ItemsSource バインドのみ)=====

        private readonly Action _rebuildMenuBar;

        /// <summary>メニューバー項目(IMenuService の Build 結果。null = 本体未設定=非表示)。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<Control>? MenuBarItems { get; set; }

        /// <summary>
        /// メニューを再構築する。有効状態(生成中)・チェック状態(表示トグル)は文脈評価なので、
        /// 対応プロパティの変化時に呼び直して表示へ反映する(状態の真実はこの VM)。
        /// </summary>
        private void BuildMenuBar() =>
            MenuBarItems = TabMenuBar.Build(
                MeshPreviewMenuContribution.MenuId, new MeshPreviewCommandContext(this));

        partial void OnIsGeneratingCollisionChanged(bool value) => BuildMenuBar();

        // dirty バッジ同期(SaveAsync 完了で自動解除される。非 UI スレッドから来ることがある)。
        private void OnDirtyChanged(AssetDirtyChanged change) => Dispatcher.UIThread.Post(() =>
        {
            if ((_asset != null && change.Id == _asset.AssetId)
                || (_skinnedAsset != null && change.Id == _skinnedAsset.AssetId))
            {
                IsDirty = change.IsDirty;
            }
        });

        /// <summary>窓クローズ時のクリーンアップ(サービスが呼ぶ)。購読を外してリークを防ぐ。</summary>
        public void Detach()
        {
            _assets.DirtyChanged -= OnDirtyChanged;
            _preview.SessionOpenSent -= OnSessionOpenSent;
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

        partial void OnSelectedViewModeChanged(ZenEditor.RuntimePreview.PreviewViewMode value)
        {
            if (value != null)
            {
                _ = _previewCommands.SetViewModeAsync(SessionId, value);
            }
        }

        partial void OnEnvironmentEnabledChanged(bool value)
        {
            _ = _previewCommands.SetEnvironmentAsync(SessionId, value);
            BuildMenuBar(); // 表示メニューのチェック状態を反映
        }

        // ===== HDR 環境の表示設定(UE の Preview Scene Settings 相当。真実 = PreviewEnvironmentSettings) =====
        // ツールバー「環境 ▾」の変更は即時にこの窓へ送り、ユーザー設定へも保存する(次に開く窓も同条件)。
        // ランタイムは Open のたびに既定へ戻すため、Open 送信(SessionOpenSent)の直後に全値を送り直す。

        /// <summary>環境の向き(Y 軸回転・度)。IBL と背景の両方に効く。</summary>
        [ObservableProperty]
        public partial double EnvironmentRotation { get; set; }

        /// <summary>環境の強度(輝度スケール。1 = 等倍)。</summary>
        [ObservableProperty]
        public partial double EnvironmentIntensity { get; set; } = 1.0;

        /// <summary>環境を背景に描くか(OFF = IBL のみ+チェッカー背景)。</summary>
        [ObservableProperty]
        public partial bool EnvironmentBackgroundVisible { get; set; } = true;

        /// <summary>背景のぼかし(mip 段。0 = 鮮明)。</summary>
        [ObservableProperty]
        public partial double EnvironmentBlur { get; set; }

        /// <summary>環境キューブの仮想パス表示(空 = 既定環境。変更は Preferences → Preview Environment)。</summary>
        [ObservableProperty]
        public partial string EnvironmentCubeLabel { get; set; } = "既定環境";

        private void LoadEnvironmentSettings()
        {
            PreviewEnvironmentSettings settings = _config.Load<PreviewEnvironmentSettings>();
            _suppressEnvironmentSave = true;
            try
            {
                EnvironmentRotation = settings.RotationDegrees;
                EnvironmentIntensity = settings.Intensity;
                EnvironmentBackgroundVisible = settings.ShowBackground;
                EnvironmentBlur = settings.BackgroundBlur;
                EnvironmentCubeLabel = settings.CubeAsset.IsValid && _registry.TryGetAsset(settings.CubeAsset, out AssetRecord cube)
                    ? cube.Path : "既定環境";
            }
            finally
            {
                _suppressEnvironmentSave = false;
            }
        }

        private void SaveEnvironmentSettings(Action<PreviewEnvironmentSettings> apply)
        {
            if (_suppressEnvironmentSave)
            {
                return;
            }
            PreviewEnvironmentSettings saved = _config.Load<PreviewEnvironmentSettings>();
            apply(saved);
            _config.Save(saved);
        }

        private void OnSessionOpenSent(ulong sessionId)
        {
            if (sessionId != SessionId)
            {
                return;
            }
            SendEnvironmentSettings();
        }

        /// <summary>この窓の環境表示設定をまとめて送る(Open 後の初期化/再送)。</summary>
        public void SendEnvironmentSettings()
        {
            _ = _previewCommands.SetEnvironmentRotationAsync(SessionId, EnvironmentRotation);
            _ = _previewCommands.SetEnvironmentIntensityAsync(SessionId, EnvironmentIntensity);
            _ = _previewCommands.SetEnvironmentBackgroundAsync(SessionId, EnvironmentBackgroundVisible);
            _ = _previewCommands.SetEnvironmentBlurAsync(SessionId, EnvironmentBlur);
        }

        /// <summary>環境表示設定を既定(向き 0 / 強度 1 / 背景 ON / ぼかし 0)へ戻す。</summary>
        [RelayCommand]
        private void ResetEnvironmentSettings()
        {
            EnvironmentRotation = 0.0;
            EnvironmentIntensity = 1.0;
            EnvironmentBackgroundVisible = true;
            EnvironmentBlur = 0.0;
        }

        partial void OnEnvironmentRotationChanged(double value)
        {
            if (_suppressEnvironmentSave) { return; }
            _ = _previewCommands.SetEnvironmentRotationAsync(SessionId, value);
            SaveEnvironmentSettings(s => s.RotationDegrees = value);
        }

        partial void OnEnvironmentIntensityChanged(double value)
        {
            if (_suppressEnvironmentSave) { return; }
            _ = _previewCommands.SetEnvironmentIntensityAsync(SessionId, value);
            SaveEnvironmentSettings(s => s.Intensity = value);
        }

        partial void OnEnvironmentBackgroundVisibleChanged(bool value)
        {
            if (_suppressEnvironmentSave) { return; }
            _ = _previewCommands.SetEnvironmentBackgroundAsync(SessionId, value);
            SaveEnvironmentSettings(s => s.ShowBackground = value);
        }

        partial void OnEnvironmentBlurChanged(double value)
        {
            if (_suppressEnvironmentSave) { return; }
            _ = _previewCommands.SetEnvironmentBlurAsync(SessionId, value);
            SaveEnvironmentSettings(s => s.BackgroundBlur = value);
        }

        /// <summary>内包コリジョン(凸包/トライメッシュ)のワイヤ表示(表示メニュー/ツールバーのトグル)。</summary>
        [ObservableProperty]
        public partial bool CollisionVisible { get; set; }

        partial void OnCollisionVisibleChanged(bool value)
        {
            _ = _channel.SendConsoleCommandAsync($"preview.collision {SessionId:x} {(value ? 1 : 0)}");
            BuildMenuBar(); // 表示メニューのチェック状態を反映
        }

        // ===== SkinnedMesh 離散 LOD(SkinnedMeshLod.md フェーズ E: 強制 LOD+統計表示)=====

        /// <summary>LOD 選択肢(-1 = 自動(画面被覆率)、0.. = 固定)。</summary>
        public sealed record LodOption(int Lod, string Label)
        {
            public override string ToString() => Label;
        }

        /// <summary>LOD ドロップダウン(Auto + LOD0..N)。LOD チェーンの無いアセットは空=非表示。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<LodOption> LodOptions { get; set; } = Array.Empty<LodOption>();

        [ObservableProperty]
        public partial LodOption? SelectedLod { get; set; }

        /// <summary>LOD チェーン(2 段以上)を持つ SkinnedMesh か(ドロップダウンの表示条件)。</summary>
        [ObservableProperty]
        public partial bool HasLods { get; set; }

        /// <summary>「LOD n: 頂点数 / 三角形数」の統計表示(ソースの ImportedMeshGeometry ヘッダから)。</summary>
        [ObservableProperty]
        public partial string LodStatus { get; set; } = string.Empty;

        private (int Vertices, int Triangles)[] _lodCounts = Array.Empty<(int, int)>();

        partial void OnSelectedLodChanged(LodOption? value)
        {
            if (value != null)
            {
                _ = _channel.SendConsoleCommandAsync($"preview.lod {SessionId:x} {value.Lod}");
                UpdateLodStatus();
            }
        }

        /// <summary>
        /// LOD 選択肢と統計を構築する(SkinnedMesh ロード時)。counts はソース bulk の
        /// ImportedMeshGeometry ヘッダ(先頭 20B)から。ランタイム側の強制は自動へリセット
        /// (窓プールの再利用で前アセットの強制 LOD を引き継がない)。
        /// </summary>
        private void ApplyLodInfo((int, int)[] counts)
        {
            _lodCounts = counts;
            HasLods = counts.Length > 1;
            _ = _channel.SendConsoleCommandAsync($"preview.lod {SessionId:x} -1");
            if (!HasLods)
            {
                LodOptions = Array.Empty<LodOption>();
                SelectedLod = null;
                UpdateLodStatus();
                return;
            }
            var options = new List<LodOption> { new(-1, "LOD: Auto") };
            for (int i = 0; i < counts.Length; ++i)
            {
                options.Add(new LodOption(i, $"LOD {i}"));
            }
            LodOptions = options;
            SelectedLod = options[0];
            UpdateLodStatus();
        }

        private void UpdateLodStatus()
        {
            if (_lodCounts.Length == 0)
            {
                LodStatus = string.Empty;
                return;
            }
            int lod = SelectedLod?.Lod ?? -1;
            LodStatus = lod >= 0 && lod < _lodCounts.Length
                ? $"LOD {lod}: {_lodCounts[lod].Vertices:N0} 頂点 / {_lodCounts[lod].Triangles:N0} 三角形"
                : _lodCounts.Length > 1
                    ? $"LOD 0–{_lodCounts.Length - 1}(自動)"
                    : $"{_lodCounts[0].Vertices:N0} 頂点 / {_lodCounts[0].Triangles:N0} 三角形";
        }

        /// <summary>
        /// LOD 統計は要約(<see cref="SkinnedMeshAsset.Summary"/>。import 時に機械生成)から読む=bulk を開かない。
        /// 要約の無い旧アセットだけ、bulk を一度読んで要約を作る(保存すれば永続化される)。
        /// bulk 内ヘッダの手書き覗き見は廃止(AssetSystemV2_BulkApi.md §5)。
        /// </summary>
        private static (int Vertices, int Triangles)[] ReadLodCounts(SkinnedMeshAsset skinned)
        {
            if (skinned.Summary.IsEmpty)
            {
                try
                {
                    MeshSourceData.Refresh(skinned);
                }
                catch (Exception e) when (e is IOException or InvalidDataException or NotSupportedException or InvalidOperationException)
                {
                    return Array.Empty<(int, int)>(); // 壊れた/読めない bulk はラベル無し(プレビュー自体は開く)
                }
            }
            var list = new List<(int, int)>(skinned.Summary.Lods.Count);
            foreach (MeshLodSummary lod in skinned.Summary.Lods)
            {
                list.Add((lod.Vertices, lod.Triangles));
            }
            return list.ToArray();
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
            else if (_skinnedAsset != null && _skinnedAsset.AssetId.IsValid)
            {
                await _assets.SaveAsync(_skinnedAsset);
            }
        }

        private async Task LoadAssetAsync(AssetId assetId)
        {
            AssetId = assetId; // ロード可否に依らず Browse(コンテンツブラウザ表示)は効かせる
            AssetHandle<StaticMeshAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<StaticMeshAsset>(assetId));
            if (!_assets.TryGet(handle, out StaticMeshAsset asset))
            {
                _asset = null;
                // SkinnedMesh も同じビューアで開く(バインドポーズ表示+Materials/Skeleton の詳細)。
                if (await TryLoadSkinnedAsync(assetId))
                {
                    return;
                }
                // 旧形式(未 migration)や型不一致。プレビュー表示自体は従来どおり動く。
                _skinnedAsset = null;
                AssetTitle = string.Empty;
                DetailsView = null;
                IsDirty = false;
                ApplyLodInfo(Array.Empty<(int, int)>());
                return;
            }

            _skinnedAsset = null;
            _asset = asset;
            ApplyLodInfo(Array.Empty<(int, int)>()); // StaticMesh は meshlet LOD(離散 LOD UI 対象外)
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

        /// <summary>
        /// SkinnedMesh アセットとして読み直す(StaticMesh と同じビューアの詳細=Materials/Skeleton 編集)。
        /// コリジョン系メニューは _asset(StaticMesh)null で自然に無効化される。
        /// </summary>
        private async Task<bool> TryLoadSkinnedAsync(AssetId assetId)
        {
            AssetHandle<SkinnedMeshAsset> handle =
                await _assets.LoadAssetAsync(new AssetId<SkinnedMeshAsset>(assetId));
            if (!_assets.TryGet(handle, out SkinnedMeshAsset skinned))
            {
                return false;
            }
            _skinnedAsset = skinned;
            AssetTitle = _registry.TryGetAsset(assetId, out AssetRecord record)
                ? Path.GetFileNameWithoutExtension(record.Path)
                : skinned.Name;
            IsDirty = _assets.IsDirty(assetId);

            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(SkinnedMeshAsset));
            var details = new DetailPanelViewModel(_undo, schema.Registry, new SelectionService(), _clipboard,
                editors: _propertyEditors);
            details.SetObject(schema.Root, new NativeTarget(skinned));
            details.ValueChanged += () =>
            {
                if (_skinnedAsset != null && _skinnedAsset.AssetId.IsValid)
                {
                    _assets.MarkDirty(_skinnedAsset.AssetId);
                }
            };
            DetailsView = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = details };
            CollisionStatus = "SkinnedMesh(コリジョン編集対象外)";

            // LOD 統計は要約から(旧アセットの初回だけ bulk 読み=ファイル I/O なのでバックグラウンド)。
            (int, int)[] counts = await Task.Run(() => ReadLodCounts(skinned));
            if (_skinnedAsset == skinned) // 窓の再利用で別アセットへ切り替わっていたら破棄
            {
                ApplyLodInfo(counts);
            }
            return true;
        }
    }
}
