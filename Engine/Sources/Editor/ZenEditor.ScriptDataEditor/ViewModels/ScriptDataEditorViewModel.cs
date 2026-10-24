using System;
using System.IO;
using System.Threading.Tasks;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.ScriptData;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.ScriptDataEditor.ViewModels
{
    /// <summary>
    /// ScriptData 資産エディタ(タブ 1 枚)の VM。値は schema(スクリプト型を含む型レジストリ)から作る詳細パネルで編集し、
    /// 保存時に ZTFS へ戻して資産へ書く(<see cref="ScriptDataAsset.SetValues"/>)。
    /// <list type="bullet">
    ///   <item>Undo は窓ローカル(詳細パネルがプロパティ編集ごとに積む)。</item>
    ///   <item>型がまだ schema に無い(ランタイムがゲームのアセンブリを読んでいない)間は編集できない。値は保持する。
    ///     C# のホットリロードで schema が更新されたら作り直す。</item>
    /// </list>
    /// </summary>
    public sealed partial class ScriptDataEditorViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly IAssetManager _assets;
        private readonly TypeRegistry _registry;
        private readonly IPropertyEditorRegistry? _editors;
        private readonly IClipboardService? _clipboard;
        private readonly ILogService? _log;
        private ScriptDataAsset? _asset;
        private ZnClass? _class;
        private StructValue? _document;

        public ScriptDataEditorViewModel(IAssetManager assets, TypeRegistry registry, IPropertyEditorRegistry? editors = null,
            IClipboardService? clipboard = null, ILogService? log = null)
        {
            _assets = assets;
            _registry = registry;
            _editors = editors;
            _clipboard = clipboard;
            _log = log;
            _assets.DirtyChanged += OnDirtyChanged;
            _registry.OverlayApplied += OnSchemaChanged;
        }

        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        /// <summary>値の詳細パネル(型が解決できないときは null)。</summary>
        [ObservableProperty]
        public partial DetailPanelViewModel? Details { get; set; }

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        /// <summary>クラス名の表示(ツールバー)。</summary>
        [ObservableProperty]
        public partial string TypeText { get; set; } = string.Empty;

        /// <summary>問題の表示(型が見つからない等。空 = 問題なし)。</summary>
        [ObservableProperty]
        public partial string Problem { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        public AssetId AssetId { get; private set; }

        public string TabTitle => string.IsNullOrEmpty(AssetTitle) ? "Script Data" : AssetTitle;
        partial void OnAssetTitleChanged(string value) => OnPropertyChanged(nameof(TabTitle));

        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        public void Detach()
        {
            _assets.DirtyChanged -= OnDirtyChanged;
            _registry.OverlayApplied -= OnSchemaChanged;
            if (Details != null)
            {
                Details.ValueChanged -= OnValueChanged;
            }
        }

        /// <summary>編集対象を結ぶ(Provider がロード済みで渡す)。</summary>
        public void SetAsset(ScriptDataAsset asset, AssetId assetId, string virtualPath)
        {
            _asset = asset;
            AssetId = assetId;
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath) ? assetId.ToString() : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = assetId.IsValid && _assets.IsDirty(assetId);
            Rebuild();
        }

        /// <summary>schema から詳細パネルを作り直す(開いたとき・C# のホットリロードで schema が変わったとき)。</summary>
        private void Rebuild()
        {
            if (_asset == null)
            {
                return;
            }
            // 編集中の値があれば、作り直す前に資産へ戻しておく(型の形が変わっても名前の一致するフィールドは残る)。
            Capture();
            if (Details != null)
            {
                Details.ValueChanged -= OnValueChanged;
            }
            _class = ScriptDataTypes.ResolveClass(_registry, _asset.TypeName);
            bool renamed = _registry.TryGetRenamed(_asset.TypeName, out string canonical);
            TypeText = renamed ? $"{canonical}(旧名 {_asset.TypeName})" : _asset.TypeName;
            if (_class == null)
            {
                _document = null;
                Details = null;
                Problem = string.IsNullOrEmpty(_asset.TypeName)
                    ? "型が指定されていません。"
                    : $"型 {_asset.TypeName} がスクリプト型 schema にありません(ゲームのアセンブリを読み込むと編集できます)。値は保持されます。";
                return;
            }
            Problem = _class.Constructible ? string.Empty : "作れない型です(抽象)。cook は失敗します。";
            _document = ScriptDataTypes.Decode(_registry, _class, _asset.Values);
            var details = new DetailPanelViewModel(Undo, _registry, new SelectionService(), _clipboard, editors: _editors);
            details.SetObject(_class, _document);
            details.ValueChanged += OnValueChanged;
            Details = details;
        }

        private void OnSchemaChanged() => Dispatcher.UIThread.Post(Rebuild);

        private void OnValueChanged()
        {
            if (AssetId.IsValid)
            {
                _assets.MarkDirty(AssetId);
            }
            IsDirty = true;
        }

        /// <summary>編集中の値を資産へ書き戻す(型が解決できていないときは何もしない=保存済みの値を消さない)。</summary>
        public void Capture()
        {
            if (_asset != null && _class != null && _document != null)
            {
                _asset.SetValues(ScriptDataTypes.Encode(_registry, _class, _document));
            }
        }

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id != AssetId)
            {
                return;
            }
            Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
        }

        [RelayCommand]
        private async Task SaveAsync()
        {
            if (_asset == null || !AssetId.IsValid)
            {
                return;
            }
            try
            {
                Capture();
                await _assets.SaveAsync(_asset);
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Error, $"Failed to save script data '{AssetTitle}': {ex.Message}", "ScriptData");
            }
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();
    }
}
