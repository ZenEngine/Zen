using System;
using System.Collections.ObjectModel;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Services;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// トーストのオーバーレイ VM。<see cref="IToastService.Shown"/> を購読して <see cref="Items"/> に積み、
    /// 各トーストの <see cref="Toast.Duration"/> 経過で自動的に外す。表示件数は <see cref="MaxVisible"/> に制限。
    /// 発火は任意スレッドなので UI スレッドへマーシャリングする。
    /// </summary>
    public sealed partial class ToastHostViewModel : ObservableObject
    {
        private const int MaxVisible = 5;

        public ObservableCollection<ToastItemViewModel> Items { get; } = new();

        public ToastHostViewModel(IToastService toasts)
        {
            toasts.Shown += OnShown;
        }

        private void OnShown(Toast toast) => Dispatcher.UIThread.Post(() =>
        {
            var item = new ToastItemViewModel(toast, Remove);
            Items.Add(item);
            while (Items.Count > MaxVisible)
            {
                Items.RemoveAt(0); // 古いものから溢れさせる。
            }
            if (toast.Duration > TimeSpan.Zero)
            {
                DispatcherTimer.RunOnce(() => Remove(item), toast.Duration);
            }
        });

        private void Remove(ToastItemViewModel item) => Items.Remove(item);
    }
}
