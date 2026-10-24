using System;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;

namespace ZenEditor.App.ViewModels
{
    /// <summary>オーバーレイに表示するトースト1件の VM。リンククリック/手動クローズを担う。</summary>
    public sealed partial class ToastItemViewModel : ObservableObject
    {
        private readonly Toast _toast;
        private readonly Action<ToastItemViewModel> _dismiss;

        public ToastItemViewModel(Toast toast, Action<ToastItemViewModel> dismiss)
        {
            _toast = toast;
            _dismiss = dismiss;
        }

        public string Message => _toast.Message;

        public ToastSeverity Severity => _toast.Severity;

        public string? LinkText => _toast.LinkText;

        /// <summary>クリック可能なリンクを表示するか(表示文字列と動作が両方あるとき)。</summary>
        public bool HasLink => !string.IsNullOrEmpty(_toast.LinkText) && _toast.OnLinkClick is not null;

        [RelayCommand]
        private void Link()
        {
            _toast.OnLinkClick?.Invoke();
            _dismiss(this); // 開いたら閉じる。
        }

        [RelayCommand]
        private void Dismiss() => _dismiss(this);
    }
}
