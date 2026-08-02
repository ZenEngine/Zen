using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Avalonia.Controls;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.Material;
using ZenEditor.MaterialInstanceEditor.Controls;
using ZenEditor.Reflection;

namespace ZenEditor.MaterialInstanceEditor.ViewModels
{
    /// <summary>プレビュー viewport の表示モード(ランタイムの per-view ViewMode 値を運ぶ)。</summary>
    public sealed record InstancePreviewViewMode(string Label, int Value)
    {
        public override string ToString() => Label;
    }

    /// <summary>
    /// Material Instance エディタ窓 **1 枚ぶん**の VM(窓ごとに 1 インスタンス)。
    ///  - 設定 UI は**詳細パネル共通基盤**(<see cref="DetailPanelViewModel"/>)。フィールド表/スロット/
    ///    baseline(継承値)の構築は <see cref="MaterialInstanceRows"/>(UI 非依存)へ分離。
    ///    override 行の可視化は Prefab と同じ流儀 — baseline に親の実効値を注入し、
    ///    「baseline と異なる行 = 変更マーク、Reset = override 解除(親値へ戻る)」。
    ///  - 保存モデル: override リストの編集は自動 dirty が効かないため、スロットの変更コールバックで
    ///    MarkDirty。AutoApply ON ならデバウンス後に SaveAsync — 以後は既存のホットリロード連鎖
    ///    (保存 → SceneSync → 再 cook → プレビュー反映)が面倒を見る(この VM は IPC で cook を蹴らない)
    ///  - 編集は窓ローカルの Undo(<see cref="Undo"/>)へ記録される(Ctrl+Z / Ctrl+Y)
    ///  - viewport ツールバー: ViewMode / HDR 環境(**この窓の SessionId 付きで** IPC 送信)
    /// </summary>
    public sealed partial class MaterialInstanceEditorViewModel : ObservableObject
    {
        private const uint MaterialTypeId = 0x4D41544Cu;         // 'MATL'
        private const uint MaterialInstanceTypeId = 0x4D415449u; // 'MATI'

        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly RuntimeChannel? _channel;
        private readonly ILogService? _log;

        private MaterialInstanceAsset? _asset;
        private AssetId _assetId;

        /// <summary>現在のフィールド表 + スロット + baseline(<see cref="RebuildDetailsAsync"/> が組む)。</summary>
        private MaterialInstanceRows.Result? _current;

        /// <summary>現在の祖先チェーンの id(根含む・leaf 除く)。祖先の保存で行を組み直す判定に使う。</summary>
        private readonly HashSet<AssetId> _ancestorIds = new();

        /// <summary>AutoApply のデバウンス(タイプ中に 1 文字ごと保存 → 再 cook が走るのを防ぐ)。</summary>
        private DispatcherTimer? _applyTimer;

        /// <summary>この窓のランタイムセッション ID(Launcher が OpenEmbedded の戻りで設定。IPC の宛先)。</summary>
        public ulong SessionId { get; set; }

        /// <summary>窓ローカルの Undo(詳細パネルの編集が記録される。窓を閉じれば履歴ごと消える)。</summary>
        public IUndoService Undo { get; } = new UndoService();

        /// <summary>ピッカー候補のサムネイル(任意。Launcher が設定・無ければグリフ)。</summary>
        public UI.Services.IThumbnailService? Thumbnails { get; set; }

        /// <summary>クリップボード(TopLevel 依存のため Launcher が窓生成後に注入)。詳細パネルのコピペ用。</summary>
        public IClipboardService? Clipboard { get; set; }

        /// <summary>
        /// 親ピッカーの候補: Material / Material Instance のみ・自分自身は不可・循環になる候補は除外。
        /// 循環判定はロード済みキャッシュ → .znasset ヘッダの Import(MATL/MATI のみ)の順で親を同期に辿る
        /// (候補列挙は同期文脈なので、ここで非同期ロードは挟めない)。
        /// </summary>
        public Func<AssetRecord, bool> ParentFilter => record =>
            (record.TypeId == MaterialTypeId || record.TypeId == MaterialInstanceTypeId)
            && record.AssetId != _assetId
            && !MaterialInstanceRows.WouldCreateCycle(record.AssetId, _assetId, ResolveParentSync);

        /// <summary>テクスチャピッカー候補の絞り込み(Texture2D のみ)。</summary>
        public Func<AssetRecord, bool> TextureFilter { get; } =
            record => record.TypeId == AssetTypeKey.Of(typeof(Texture2DAsset));

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>ON = 行編集をデバウンス保存し、既存ホットリロードでプレビューへ即反映する。</summary>
        [ObservableProperty]
        public partial bool AutoApply { get; set; } = true;

        /// <summary>親(または遡上)が解決できない理由(null = 正常)。行が出ない状態を無言にしない。</summary>
        [ObservableProperty]
        public partial string? ParentError { get; set; }

        [ObservableProperty]
        public partial IReadOnlyList<OrphanOverrideRowViewModel> OrphanRows { get; set; } =
            Array.Empty<OrphanOverrideRowViewModel>();

        /// <summary>孤立 override セクションの表示可否(空なら出さない)。</summary>
        public bool HasOrphans => OrphanRows.Count > 0;

        /// <summary>
        /// 設定 UI 本体(親参照 + パラメータ表)。ビューは DataTemplate 経由で表示するだけ。
        /// **遅延構築**: DetailPanelViewModel は内部で Avalonia コントロール(編集子)を組むため、
        /// ヘッドレスの VM 単体テストがプラットフォーム初期化に触れないよう、バインド(UI)の読取時に組む。
        /// </summary>
        public DetailPanelViewModel? Details
        {
            get
            {
                if (!_detailsBuilt)
                {
                    _detailsBuilt = true;
                    _details = BuildDetails();
                }
                return _details;
            }
        }

        private DetailPanelViewModel? _details;
        private bool _detailsBuilt;

        [ObservableProperty]
        public partial InstancePreviewViewMode SelectedViewMode { get; set; }

        /// <summary>HDR 環境マップ表示(OFF = devsky)。ランタイム側にマップが無ければ実質 no-op。</summary>
        [ObservableProperty]
        public partial bool EnvironmentEnabled { get; set; } = true;

        /// <summary>値はランタイム ViewMode(RenderViewSettings.h)と一致させること(StaticMesh ビューアと同一)。</summary>
        public IReadOnlyList<InstancePreviewViewMode> ViewModes { get; } = new[]
        {
            new InstancePreviewViewMode("Lit", 0),
            new InstancePreviewViewMode("Base Color", 2),
            new InstancePreviewViewMode("World Normal", 3),
            new InstancePreviewViewMode("Roughness", 4),
            new InstancePreviewViewMode("Metallic", 5),
        };

        public MaterialInstanceEditorViewModel(
            IAssetManager assets, IAssetRegistry registry, IContentMount mount,
            RuntimeChannel? channel = null, ILogService? log = null)
        {
            _assets = assets;
            _registry = registry;
            _mount = mount;
            _channel = channel;
            _log = log;
            SelectedViewMode = ViewModes[0];
            _assets.DirtyChanged += OnDirtyChanged; // 窓クローズで Detach 時に解除(VM は窓ごと=リーク防止)
            _assets.Saved += OnSaved;
        }

        /// <summary>窓クローズ時のクリーンアップ(Launcher が呼ぶ)。購読を外してリークを防ぐ。</summary>
        public void Detach()
        {
            _assets.DirtyChanged -= OnDirtyChanged;
            _assets.Saved -= OnSaved;
            _applyTimer?.Stop();
            _details?.Dispose();
        }

        /// <summary>編集対象を結ぶ(Provider がロード済みで渡す)。行を組む。</summary>
        public void SetAsset(MaterialInstanceAsset asset, AssetId assetId, string virtualPath)
        {
            _asset = asset;
            _assetId = assetId;
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath)
                ? assetId.ToString()
                : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = _assets.IsDirty(assetId);
            _ = RebuildDetailsAsync();
        }

        partial void OnAutoApplyChanged(bool value)
        {
            if (value && _asset != null && _assets.IsDirty(_assetId))
            {
                ScheduleAutoApply(); // OFF 中に溜めた編集を ON で流す
            }
        }

        partial void OnOrphanRowsChanged(IReadOnlyList<OrphanOverrideRowViewModel> value) =>
            OnPropertyChanged(nameof(HasOrphans));

        partial void OnSelectedViewModeChanged(InstancePreviewViewMode value)
        {
            if (value != null)
            {
                _ = _channel?.SendConsoleCommandAsync($"preview.viewmode {SessionId:x} {value.Value}");
            }
        }

        partial void OnEnvironmentEnabledChanged(bool value) =>
            _ = _channel?.SendConsoleCommandAsync($"preview.env {SessionId:x} {(value ? 1 : 0)}");

        /// <summary>明示保存。dirty → Save → 既存ホットリロードで再 cook されプレビューへ反映。</summary>
        [RelayCommand]
        private async Task SaveAsync()
        {
            if (_asset != null && _assetId.IsValid)
            {
                await _assets.SaveAsync(_asset);
            }
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();

        // ===== 詳細パネルの構築 =====

        /// <summary>
        /// チェーンを解決してフィールド表を組み直す。遡上/マージの規則は <see cref="MaterialInstanceChain"/> が
        /// 唯一の真実 — ここでは祖先を先に非同期ロードしてキャッシュし、同期の TryResolve へ渡すだけ。
        /// </summary>
        private async Task RebuildDetailsAsync()
        {
            MaterialInstanceAsset? leaf = _asset;
            if (leaf == null)
            {
                return;
            }

            // 親チェーンの先読み(TryResolve は同期契約)。循環/深さ超過は TryResolve 側が報告する。
            var cache = new Dictionary<AssetId, object?>();
            _ancestorIds.Clear();
            AssetId current = leaf.Parent;
            while (current.IsValid && !cache.ContainsKey(current)
                && cache.Count <= MaterialInstanceChain.MaxDepth)
            {
                object? loaded = await LoadMaterialOrInstanceAsync(current);
                cache[current] = loaded;
                _ancestorIds.Add(current);
                current = loaded is MaterialInstanceAsset instance ? instance.Parent : AssetId.Empty;
            }

            if (_asset != leaf)
            {
                return; // ロード中に対象が差し替わった(遅延結果で新しい行を潰さない)
            }

            MaterialInstanceRows.Result result;
            if (MaterialInstanceChain.TryResolve(
                    leaf, _assetId, id => cache.GetValueOrDefault(id),
                    out MaterialAsset? root,
                    out IReadOnlyList<MaterialInstanceAsset> chain,
                    out string? error)
                && root != null)
            {
                ParentError = null;
                result = MaterialInstanceRows.Build(root, chain, OnOverridesEdited);
            }
            else
            {
                // チェーンが解決できなくてもパネルは出す(親フィールドだけ)— 親を直す導線を残す。
                ParentError = error;
                result = new MaterialInstanceRows.Result();
            }

            AddParentField(result, leaf);
            _current = result;
            OrphanRows = result.Orphans;
            InvalidateDetails();
        }

        /// <summary>親参照フィールドを先頭へ差し込む(パラメータではない特別行。編集は循環検証を通す)。</summary>
        private void AddParentField(MaterialInstanceRows.Result result, MaterialInstanceAsset leaf)
        {
            var field = new Property
            {
                Name = MaterialInstanceRows.ParentFieldName,
                Category = "General",
                Type = ZnTypeRef.String, // 値 = AssetId 文字列(編集子はメタでアセットピッカーに差し替わる)
                Meta = new Dictionary<string, string>
                {
                    [MaterialInstanceRows.AssetPickerMeta] = MaterialInstanceRows.ParentPicker,
                },
            };
            result.Fields.Insert(0, field);
            result.Target.Add(field.Name, new DelegateValueSlot(
                () => new ScalarValue(leaf.Parent.IsValid ? leaf.Parent.ToString() : string.Empty),
                value =>
                {
                    if (value is ScalarValue scalar)
                    {
                        ChangeParent(AssetId.TryParse(scalar.AsString(), out AssetId id) ? id : AssetId.Empty);
                    }
                }));
        }

        /// <summary>
        /// 親の変更(詳細パネルの Parent スロット経由の唯一の出口)。ピッカーのフィルタが自己参照/循環を
        /// 弾いているが、値経路(ペースト等)はここが最後の砦(fail-closed)。
        /// </summary>
        private void ChangeParent(AssetId value)
        {
            if (_asset == null || _asset.Parent == value)
            {
                return;
            }
            if (value == _assetId
                || (value.IsValid
                    && MaterialInstanceRows.WouldCreateCycle(value, _assetId, ResolveParentSync)))
            {
                ParentError = "この親は選べません(自分自身か、親チェーンが循環します)。";
                InvalidateDetails(); // ピッカーの表示を実値(変更前)へ戻す
                return;
            }
            _asset.Parent = value; // [ObservableProperty] setter = 自動 dirty
            _ = RebuildDetailsAsync();
            ScheduleAutoApply();
        }

        /// <summary>
        /// 詳細パネル VM の実構築(遅延)。baseline に親の実効値(継承値)を注入し、
        /// 「override された行だけ変更マーク・Reset = override 解除」を共通基盤の機構だけで成立させる。
        /// </summary>
        private DetailPanelViewModel? BuildDetails()
        {
            if (_current == null)
            {
                return null;
            }

            // アセットピッカーは DetailPanel の拡張点(RegisterEditor)から差す(基盤は AssetId を知らない)。
            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor(CreateAssetPicker);

            var details = new DetailPanelViewModel(
                Undo,
                MaterialInstanceRows.Registry,
                new SelectionService(), // 窓ローカル(本体の選択と混ざらない)
                Clipboard,
                editors: editors);
            details.Baseline = (_, field) => BaselineOf(field); // SetFields より先に(初回ビルドが参照する)
            details.SetFields(AssetTitle, _current.Fields, _current.Target);
            return details;
        }

        /// <summary>行の「元の値」。パラメータ = 継承値(親の実効値)、親参照 = 現在値(override 概念なし)。</summary>
        private PropertyValue? BaselineOf(Property field)
        {
            if (field.Name == MaterialInstanceRows.ParentFieldName)
            {
                // 親は「変更マーク/Reset」の対象にしない(baseline = 常に現在値)。
                return new ScalarValue(
                    _asset != null && _asset.Parent.IsValid ? _asset.Parent.ToString() : string.Empty);
            }
            return _current != null && _current.Baselines.TryGetValue(field.Name, out PropertyValue? value)
                ? value.Clone()
                : null;
        }

        /// <summary>
        /// メタ <see cref="MaterialInstanceRows.AssetPickerMeta"/> の付いたフィールドに検索付きアセットピッカー
        /// (サムネ付き)を差す。DetailPanel 標準の AssetReferencePropertyEditor は単一型制約前提で
        /// 「MATL または MATI」「循環除外」の述語フィルタを表現できないため、こちらを使う。
        /// </summary>
        private Control? CreateAssetPicker(PropertyHandle handle)
        {
            string? kind = handle.Desc.GetMeta(MaterialInstanceRows.AssetPickerMeta);
            if (kind == null)
            {
                return null;
            }

            var picker = new AssetPickerButton
            {
                MinWidth = 220,
                Registry = _registry,
                Thumbnails = Thumbnails,
                Filter = kind == MaterialInstanceRows.ParentPicker ? ParentFilter : TextureFilter,
            };

            bool syncing = false;
            void Sync()
            {
                syncing = true;
                picker.SelectedId = AssetId.TryParse(handle.GetString(), out AssetId id) ? id : AssetId.Empty;
                syncing = false;
            }
            Sync();

            picker.PropertyChanged += (_, e) =>
            {
                if (e.Property == AssetPickerButton.SelectedIdProperty && !syncing)
                {
                    handle.SetString(picker.SelectedId.IsValid ? picker.SelectedId.ToString() : string.Empty);
                }
            };
            handle.Changed += Sync; // 外部変更(Undo / Reset / ペースト)に追従
            return picker;
        }

        /// <summary>詳細パネル VM を作り直す(フィールド表の差し替え時)。次のバインド読取で再構築される。</summary>
        private void InvalidateDetails()
        {
            _details?.Dispose();
            _details = null;
            _detailsBuilt = false;
            OnPropertyChanged(nameof(Details));
        }

        /// <summary>override リストが編集されたときの唯一の出口: dirty 化 + AutoApply。</summary>
        private void OnOverridesEdited()
        {
            if (_asset == null || !_assetId.IsValid)
            {
                return;
            }
            _assets.MarkDirty(_assetId);
            ScheduleAutoApply();
        }

        private void ScheduleAutoApply()
        {
            if (!AutoApply)
            {
                return;
            }
            if (_applyTimer == null)
            {
                _applyTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(300) };
                _applyTimer.Tick += (_, _) =>
                {
                    _applyTimer!.Stop();
                    _ = SaveAsync();
                };
            }
            _applyTimer.Stop();
            _applyTimer.Start(); // 再スタート = デバウンス(連続編集中は保存しない)
        }

        private async Task<object?> LoadMaterialOrInstanceAsync(AssetId id)
        {
            if (!_registry.TryGetAsset(id, out AssetRecord record))
            {
                return null;
            }
            if (record.TypeId == MaterialTypeId)
            {
                AssetHandle<MaterialAsset> handle =
                    await _assets.LoadAssetAsync(new AssetId<MaterialAsset>(id));
                return _assets.TryGet(handle, out MaterialAsset material) ? material : null;
            }
            if (record.TypeId == MaterialInstanceTypeId)
            {
                AssetHandle<MaterialInstanceAsset> handle =
                    await _assets.LoadAssetAsync(new AssetId<MaterialInstanceAsset>(id));
                return _assets.TryGet(handle, out MaterialInstanceAsset instance) ? instance : null;
            }
            return null; // Material 系ではない → TryResolve が「解決できません」を報告する
        }

        /// <summary>
        /// 循環判定用の同期な親引き。ロード済みキャッシュが最優先(未保存の Parent 変更が真実)。
        /// 未ロードは .znasset ヘッダの Import から MATL/MATI の id を親とみなす — MATI の Material 系
        /// import は親参照だけなので同値(テクスチャ override は TEX2 で型が違う)。
        /// </summary>
        private AssetId ResolveParentSync(AssetId id)
        {
            if (_assets.TryGetUntyped(new AssetHandle(id), out Asset loaded))
            {
                return loaded is MaterialInstanceAsset instance ? instance.Parent : AssetId.Empty;
            }
            if (_registry.TryGetAsset(id, out AssetRecord record)
                && record.TypeId == MaterialInstanceTypeId
                && _mount.TryResolve(record.Path, out string realPath)
                && !string.IsNullOrEmpty(realPath)
                && AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
            {
                foreach (AssetImport import in header.Imports)
                {
                    if (_registry.TryGetAsset(import.Id, out AssetRecord target)
                        && (target.TypeId == MaterialTypeId || target.TypeId == MaterialInstanceTypeId))
                    {
                        return import.Id;
                    }
                }
            }
            return AssetId.Empty;
        }

        // ===== 外部イベント =====

        // dirty バッジ同期(SaveAsync 完了で自動解除される。非 UI スレッドから来ることがある)。
        private void OnDirtyChanged(AssetDirtyChanged change) => Dispatcher.UIThread.Post(() =>
        {
            if (_asset != null && change.Id == _assetId)
            {
                IsDirty = change.IsDirty;
            }
        });

        // 祖先(根/中間インスタンス)の保存 = 継承値が変わった可能性 → 行を組み直す。
        // 自分の再 cook は cook-on-resolve の staleness が拾う(ここから IPC は蹴らない)。
        private void OnSaved(AssetId id) => Dispatcher.UIThread.Post(() =>
        {
            if (_ancestorIds.Contains(id))
            {
                _ = RebuildDetailsAsync();
            }
        });
    }
}
