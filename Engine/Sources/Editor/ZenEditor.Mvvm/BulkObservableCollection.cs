using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.ComponentModel;

namespace ZenEditor.Mvvm
{
    /// <summary>
    /// 一括置換を<b>1回の Reset 通知</b>で行える ObservableCollection。大量件数(検索/巨大フォルダ)の流入を
    /// 1件ずつ Add すると CollectionChanged が件数ぶん飛んで UI を塞ぐので、まとめて差し替える。
    /// </summary>
    public sealed class BulkObservableCollection<T> : ObservableCollection<T>
    {
        public void ReplaceAll(IEnumerable<T> items)
        {
            Items.Clear();
            foreach (T item in items)
            {
                Items.Add(item);
            }
            OnPropertyChanged(new PropertyChangedEventArgs(nameof(Count)));
            OnPropertyChanged(new PropertyChangedEventArgs("Item[]"));
            OnCollectionChanged(new NotifyCollectionChangedEventArgs(NotifyCollectionChangedAction.Reset));
        }
    }
}
