using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Threading.Tasks;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Controls.Curves;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Curve;
using ZenEditor.CurveEditor.Document;
using ZenEditor.UndoRedo;

namespace ZenEditor.CurveEditor.ViewModels
{
    /// <summary>チャンネル 1 本の見出し行(表示トグル + 外挿)。書き込みは Document 経由(外挿は Undo に積む)。</summary>
    public sealed partial class CurveChannelItem : ObservableObject
    {
        private readonly CurveAssetDocument _document;
        private bool _syncing;

        public CurveChannelItem(CurveAssetDocument document, int index)
        {
            _document = document;
            Index = index;
            Name = document.ChannelName(index);
            Sync();
        }

        public int Index { get; }
        public string Name { get; }

        [ObservableProperty]
        public partial bool IsVisible { get; set; }

        [ObservableProperty]
        public partial CurveExtrapolation PreExtrapolation { get; set; }

        [ObservableProperty]
        public partial CurveExtrapolation PostExtrapolation { get; set; }

        /// <summary>Document の現在値へ表示を合わせる(Undo/Redo 後)。</summary>
        public void Sync()
        {
            _syncing = true;
            try
            {
                IsVisible = _document.IsChannelVisible(Index);
                PreExtrapolation = _document.PreExtrapolationOf(Index);
                PostExtrapolation = _document.PostExtrapolationOf(Index);
            }
            finally
            {
                _syncing = false;
            }
        }

        partial void OnIsVisibleChanged(bool value)
        {
            if (!_syncing) { _document.SetChannelVisible(Index, value); }
        }

        partial void OnPreExtrapolationChanged(CurveExtrapolation value)
        {
            if (!_syncing && value != _document.PreExtrapolationOf(Index)) { _document.SetExtrapolation(Index, value, null); }
        }

        partial void OnPostExtrapolationChanged(CurveExtrapolation value)
        {
            if (!_syncing && value != _document.PostExtrapolationOf(Index)) { _document.SetExtrapolation(Index, null, value); }
        }
    }

    /// <summary>
    /// カーブ資産(CurveFloat / CurveVector / CurveLinearColor)エディタタブ 1 枚ぶんの VM。
    /// 編集の実体は <see cref="Document"/>(UI 非依存)。ここは Undo 登録・dirty・保存・チャンネル見出しを受け持つ。
    /// Undo は窓ローカル(<see cref="Undo"/>)。1 ジェスチャ / 1 操作 = 1 件(Document の EditCommitted)。
    /// </summary>
    public sealed partial class CurveAssetEditorViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly IAssetManager _assets;
        private readonly ILogService? _log;
        private bool _applyingUndo;

        public CurveAssetEditorViewModel(IAssetManager assets, ILogService? log = null)
        {
            _assets = assets;
            _log = log;
            _assets.DirtyChanged += OnDirtyChanged;
        }

        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        [ObservableProperty]
        public partial CurveAssetDocument? Document { get; set; }

        public ObservableCollection<CurveChannelItem> ChannelItems { get; } = new();

        public IReadOnlyList<CurveExtrapolation> ExtrapolationChoices { get; } = Enum.GetValues<CurveExtrapolation>();

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        [ObservableProperty]
        public partial long Playhead { get; set; }

        /// <summary>型の表示名(ツールバー)。</summary>
        public string KindText => Document?.Asset switch
        {
            CurveFloatAsset => "Curve Float",
            CurveVectorAsset => "Curve Vector",
            CurveLinearColorAsset => "Curve Linear Color",
            _ => "Curve",
        };

        /// <summary>色カーブならプレビュー帯を出す。</summary>
        public bool IsColorCurve => Document?.Asset is CurveLinearColorAsset;

        public AssetId AssetId { get; private set; }

        // ===== タブ契約 =====
        public string TabTitle => string.IsNullOrEmpty(AssetTitle) ? KindText : AssetTitle;
        partial void OnAssetTitleChanged(string value) => OnPropertyChanged(nameof(TabTitle));
        public Action? CloseWindow { get; private set; }
        Action? ZenEditor.UI.IEditorTabDocument.CloseTab { set => CloseWindow = value; }
        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        public void Detach()
        {
            _assets.DirtyChanged -= OnDirtyChanged;
            if (Document != null)
            {
                Document.EditCommitted -= OnEditCommitted;
                Document.Restored -= SyncChannelItems;
            }
        }

        /// <summary>編集対象を結ぶ(Provider がロード済みで渡す)。</summary>
        public void SetAsset(CurveAssetBase asset, AssetId assetId, string virtualPath)
        {
            AssetId = assetId;
            OnPropertyChanged(nameof(AssetId));
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath) ? assetId.ToString() : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = assetId.IsValid && _assets.IsDirty(assetId);
            if (Document != null)
            {
                Document.EditCommitted -= OnEditCommitted;
                Document.Restored -= SyncChannelItems;
            }
            var doc = new CurveAssetDocument(asset);
            doc.EditCommitted += OnEditCommitted;
            doc.Restored += SyncChannelItems;
            Document = doc;
            ChannelItems.Clear();
            for (int c = 0; c < doc.ChannelCount; c++) { ChannelItems.Add(new CurveChannelItem(doc, c)); }
            OnPropertyChanged(nameof(KindText));
            OnPropertyChanged(nameof(IsColorCurve));
            OnPropertyChanged(nameof(TabTitle));
        }

        private void SyncChannelItems()
        {
            foreach (CurveChannelItem item in ChannelItems) { item.Sync(); }
        }

        [RelayCommand]
        private void FrameAll() => Document?.FrameAll();

        /// <summary>全チャンネルの外挿を一括で変える(Undo 1 件)。</summary>
        public void SetAllExtrapolation(CurveExtrapolation? pre, CurveExtrapolation? post) => Document?.SetExtrapolation(-1, pre, post);

        // ===== Undo / dirty / 保存 =====

        private void OnEditCommitted(CurveAssetEdit edit)
        {
            if (_applyingUndo || Document == null) { return; }
            CurveAssetDocument doc = Document;
            Undo.Push(edit.Label,
                undo: () => { _applyingUndo = true; try { doc.Restore(edit.Before); } finally { _applyingUndo = false; } },
                redo: () => { _applyingUndo = true; try { doc.Restore(edit.After); } finally { _applyingUndo = false; } });
            SyncChannelItems();
            MarkDirty();
        }

        private void MarkDirty()
        {
            if (AssetId.IsValid) { _assets.MarkDirty(AssetId); }
            IsDirty = true;
        }

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id != AssetId) { return; }
            Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
        }

        [RelayCommand]
        private async Task SaveAsync()
        {
            if (Document == null || !AssetId.IsValid) { return; }
            try
            {
                Document.Capture();
                await _assets.SaveAsync(Document.Asset);
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Error, $"Failed to save curve '{AssetTitle}': {ex.Message}", "Curve");
            }
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();
    }
}
