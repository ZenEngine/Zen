using System;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.ContentsBrowser.Models;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    public partial class AssetViewItem : ObservableObject
    {
        private readonly ContentBrowserItem _item;

        // 確定後の表示名。実体（実フォルダ／DB）に合わせて補正済みの名前を入れる。
        private string? _displayNameOverride;

        public AssetViewItem(ContentBrowserItem item)
        {
            _item = item;
        }

        public string DisplayName => _displayNameOverride ?? _item.GetDisplayName();

        public bool IsFolder => _item.GetPrimaryInternalItem()?.IsFolder() ?? false;

        /// <summary>仮想アセットパス（例: "/Assets/Fonts"）。</summary>
        public string VirtualPath => _item.GetPrimaryInternalItem()?.VirtualPath ?? string.Empty;

        /// <summary>当面はアイコン代わりの簡易グリフ（サムネイル未対応）。</summary>
        public string Glyph => IsFolder ? "📁" : "📄";

        /// <summary>インライン編集（EditableTextBox）中かどうか。</summary>
        [ObservableProperty]
        private bool _isEditing;

        /// <summary>編集用バッファ。確定するまで DisplayName には反映しない。</summary>
        [ObservableProperty]
        private string _editingName = string.Empty;

        /// <summary>編集中テキストが無効（使用不可文字・重複・空）なとき true。赤枠表示に使う。</summary>
        [ObservableProperty]
        private bool _hasError;

        /// <summary>編集中テキストの妥当性判定（VM が設定）。true=有効。</summary>
        public Func<string, bool>? Validator { get; set; }

        partial void OnEditingNameChanged(string value)
        {
            HasError = Validator != null && !Validator(value);
        }

        /// <summary>編集を開始する（現在の表示名をバッファに入れて TextBox を出す）。</summary>
        public void BeginRename()
        {
            EditingName = DisplayName;
            HasError = Validator != null && !Validator(EditingName);
            IsEditing = true;
        }

        /// <summary>補正済みの最終名を表示へ反映して編集を終える。</summary>
        public void ApplyName(string finalName)
        {
            _displayNameOverride = finalName;
            OnPropertyChanged(nameof(DisplayName));
            EndEditing();
        }

        /// <summary>表示名を変えずに編集状態だけ終える。</summary>
        public void EndEditing()
        {
            IsEditing = false;
            HasError = false;
        }
    }
}
