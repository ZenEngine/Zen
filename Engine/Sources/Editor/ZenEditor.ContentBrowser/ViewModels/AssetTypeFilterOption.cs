using System;
using CommunityToolkit.Mvvm.ComponentModel;

namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>型フィルタ popup の1項目(アセット型 + チェック状態)。</summary>
    public sealed partial class AssetTypeFilterOption : ObservableObject
    {
        private readonly Action _onChanged;

        public AssetTypeFilterOption(string name, AssetTypeId typeId, Action onChanged)
        {
            Name = name;
            TypeId = typeId;
            _onChanged = onChanged;
        }

        public string Name { get; }
        public AssetTypeId TypeId { get; }

        [ObservableProperty]
        public partial bool IsSelected { get; set; }

        partial void OnIsSelectedChanged(bool value) => _onChanged();
    }
}
