namespace ZenEditor.UI
{
    /// <summary>
    /// OS シェル連携(エクスプローラで表示 / 関連付けアプリで開く)の seam。
    /// 実装はプラットフォーム側(Windows: <c>ZenEditor.Platform.Windows.Ui</c>)がホストの DI へ登録する —
    /// UI 基盤は P/Invoke を持たない。未登録(非 Windows・ヘッドレス)のときは呼び出し側が
    /// null 扱いで黙ってスキップする(エディタ機能は継続)。
    /// </summary>
    public interface IShellService
    {
        /// <summary>フォルダなら開く、ファイルならその親フォルダを開いて選択する。ベストエフォート。</summary>
        void Reveal(string path);

        /// <summary>ファイル/URL を OS の関連付けアプリで開く(例: .wpix→PIX、http(s)→既定ブラウザ)。ベストエフォート。</summary>
        void Open(string pathOrUrl);
    }
}
