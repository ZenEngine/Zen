using System.Collections;
using System.ComponentModel;

namespace ZenEditor.UI
{
    /// <summary>
    /// タブ化できるエディタドキュメント(通常は VM)の契約。
    /// <see cref="EditorTabWindow.Open(Avalonia.Controls.Control, IEditorTabDocument)"/> に view と一緒に渡すと、
    /// タブ生成・タイトル/メニューバーの追従・「閉じる」結線・クローズ時の後始末まで自動で配線される ——
    /// エディタ側はこの契約を実装するだけでタブ/ドッキング対応になる(ランチャごとの手書き結線を無くす)。
    /// </summary>
    public interface IEditorTabDocument : INotifyPropertyChanged
    {
        /// <summary>タブ見出し(アセット名等)。変化は <see cref="INotifyPropertyChanged"/> で追従される。</summary>
        string TabTitle { get; }

        /// <summary>
        /// 未保存の編集があるか。true の間タブ見出しの横に「*」が出る(保存状態の表示はここ一箇所。
        /// シェルフ等に別の印は置かない)。変化は <see cref="INotifyPropertyChanged"/> で追従される。
        /// 保存概念を持たないツール窓は既定(false)のままでよい。
        /// </summary>
        bool IsDirty => false;

        /// <summary>
        /// このタブがアクティブな間に出すメニューバー項目(AvaloniaMenuFactory.BuildItems の結果等)。
        /// null = メニュー無し。変化は <see cref="INotifyPropertyChanged"/> で追従される。
        /// </summary>
        IEnumerable? TabMenuItems => null;

        /// <summary>
        /// タブを閉じる操作の注入(File &gt; Close 等の実体)。閉じる項目を持たないエディタは無視してよい。
        /// </summary>
        Action? CloseTab { set { } }

        /// <summary>タブが閉じたとき(X ボタン/ホスト窓クローズ)の後始末。購読解除はここで。</summary>
        void OnTabClosed() { }

        /// <summary>
        /// このタブ独自の Undo 履歴(アセットエディタの窓ローカル Undo)。null = 持たない(レベルの Undo を使う)。
        /// タブがアクティブな間、ホスト窓の Undo / Redo(Ctrl+Z・Ctrl+Y・メニュー・ツールバー)はこちらへ届く。
        /// フォーカスがタブの中身の外へ出ていても(ボタンが消えた・行を作り直した・背景をクリックした)同じ。
        /// </summary>
        ZenEditor.UndoRedo.IUndoRedo? UndoHistory => null;
    }
}
