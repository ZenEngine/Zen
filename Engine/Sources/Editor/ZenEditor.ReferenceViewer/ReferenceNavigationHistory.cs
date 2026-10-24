using System.Collections.Generic;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>
    /// リファレンスビューアの遷移履歴(戻る/進む)。ブラウザ式:
    /// 新しい遷移で現在を戻る側へ積み、進む側は破棄する。
    /// 純ロジックなので単体テストしやすいよう ViewModel から分離している
    /// (コンテンツブラウザの NavigationHistory と同じ流儀。こちらは AssetId 型)。
    /// </summary>
    public sealed class ReferenceNavigationHistory
    {
        private readonly Stack<AssetId> _back = new();
        private readonly Stack<AssetId> _forward = new();

        /// <summary>現在の注目アセット。初期表示前は無効 id。</summary>
        public AssetId Current { get; private set; }

        public bool CanBack => _back.Count > 0;
        public bool CanForward => _forward.Count > 0;

        /// <summary>初期表示(外部からの Open)。履歴には積まず、ここを起点にする。</summary>
        public void Reset(AssetId initial)
        {
            _back.Clear();
            _forward.Clear();
            Current = initial;
        }

        /// <summary>
        /// 新しいアセットへ遷移する(現在を戻る履歴へ積み、進む履歴は破棄)。
        /// 現在と同じ id への再遷移は no-op(履歴を汚さない)。遷移したら true。
        /// </summary>
        public bool NavigateTo(AssetId id)
        {
            if (id == Current)
            {
                return false;
            }
            if (Current.IsValid)
            {
                _back.Push(Current);
            }
            _forward.Clear();
            Current = id;
            return true;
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
