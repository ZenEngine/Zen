using ZenEditor.UI;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// ビューポート（埋め込みランタイム）の起動/停止を仲介する。
    /// 実体の <see cref="NativeAppHost"/> は <c>ViewportView</c> が生成して登録する。
    /// メニュー(Viewport → Launch/Stop)からはこのサービス経由で制御する。
    /// </summary>
    public sealed class ViewportService
    {
        public NativeAppHost? Host { get; set; }

        public string ExePath { get; set; } = string.Empty;

        public void Start()
        {
            if (Host != null)
            {
                Host.ExePath = ExePath;
                Host.IsVisible = true; // 一度終了して隠している場合に再表示してアタッチさせる
                Host.Restart();
            }
        }

        public void Stop()
        {
            if (Host != null)
            {
                Host.Stop();
                Host.IsVisible = false; // ネイティブ窓を外してドック可能に戻す
            }
        }
    }
}
