using System.Collections.Generic;

namespace ZenEditor.ContentsBrowser.ViewModels
{
    /// <summary>
    /// コンテンツブラウザのフォルダ移動履歴(エクスプローラ風の戻る/進む)。
    /// 純ロジックなので単体テストしやすいよう ViewModel から分離している。
    /// </summary>
    public sealed class NavigationHistory
    {
        private readonly Stack<string> _back = new();
        private readonly Stack<string> _forward = new();

        public string Current { get; private set; }

        public bool CanBack => _back.Count > 0;
        public bool CanForward => _forward.Count > 0;

        public NavigationHistory(string initial)
        {
            Current = initial;
        }

        /// <summary>新しいフォルダへ移動する（戻る履歴を積み、進む履歴は消す）。</summary>
        public void NavigateTo(string path)
        {
            if (path == Current)
            {
                return;
            }
            _back.Push(Current);
            _forward.Clear();
            Current = path;
        }

        /// <summary>1つ前へ戻る。戻れたら true。</summary>
        public bool Back()
        {
            if (_back.Count == 0)
            {
                return false;
            }
            _forward.Push(Current);
            Current = _back.Pop();
            return true;
        }

        /// <summary>1つ先へ進む。進めたら true。</summary>
        public bool Forward()
        {
            if (_forward.Count == 0)
            {
                return false;
            }
            _back.Push(Current);
            Current = _forward.Pop();
            return true;
        }
    }
}
