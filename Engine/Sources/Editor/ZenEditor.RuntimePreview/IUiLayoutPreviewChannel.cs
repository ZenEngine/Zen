using System;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.Ipc;

namespace ZenEditor.RuntimePreview
{
    /// <summary>UI レイアウトプレビューの出来事の種類(ランタイムの UiLayoutPreviewEventMsg.kind)。</summary>
    public enum UiLayoutPreviewEventKind : uint
    {
        /// <summary>クリックでノードを選んだ(Text = データ子インデックスのパス "0/2/1"、ルート = "")。</summary>
        Picked = 0,
        /// <summary>マークアップを表示した。</summary>
        Loaded = 1,
        /// <summary>マークアップを読めなかった(Text = 理由。表示は前の状態のまま)。</summary>
        LoadFailed = 2,
        /// <summary>ドラッグで部品を動かした(Text = "パス|x|y"。x/y = 離した時点の anchorOffset、論理 px の整数)。</summary>
        Moved = 3,
        /// <summary>右クリックでメニューを求めた(Text = "パス|x|y"。x/y = プレビュー窓のクライアント物理 px。選択は直前の Picked で済んでいる)。</summary>
        ContextMenu = 4,
    }

    public readonly record struct UiLayoutPreviewEvent(ulong SessionId, UiLayoutPreviewEventKind Kind, string Text);

    /// <summary>
    /// UI レイアウトエディタのライブプレビュー用の契約(UiLayoutEditor.md P2)。機能エディタはトランスポート
    /// (<c>ZenEditor.Ipc</c>)を知らない —— 送受信はこの抽象の背後に置く(<see cref="IPreviewCommands"/> と同じ境界)。
    /// </summary>
    public interface IUiLayoutPreviewChannel
    {
        /// <summary>表示するマークアップ・選択・決めた解像度(宣言的全量。UI はこの解像度で並べ、枠に収めて映す)。</summary>
        Task SendStateAsync(ulong sessionId, string markup, string selectedPath, uint designWidth, uint designHeight);

        /// <summary>ランタイムからの出来事(UI スレッドで通知。sessionId で自分の分を選ぶ)。</summary>
        event Action<UiLayoutPreviewEvent>? EventReceived;
    }

    /// <summary><see cref="IUiLayoutPreviewChannel"/> のランタイム実装。受信の購読は 1 回だけ(RuntimeChannel.On は型ごとに 1 つ)。</summary>
    internal sealed class RuntimeUiLayoutPreviewChannel : IUiLayoutPreviewChannel
    {
        private readonly RuntimeChannel _channel;

        public RuntimeUiLayoutPreviewChannel(RuntimeChannel channel)
        {
            _channel = channel;
            _channel.On<ZenEditor.Generated.Cpp.UiLayoutPreviewEventMsgReader>(msg =>
            {
                var e = new UiLayoutPreviewEvent(msg.SessionId, (UiLayoutPreviewEventKind)msg.Kind, msg.Text);
                Dispatcher.UIThread.Post(() => EventReceived?.Invoke(e));
            });
        }

        public event Action<UiLayoutPreviewEvent>? EventReceived;

        public Task SendStateAsync(ulong sessionId, string markup, string selectedPath, uint designWidth, uint designHeight) =>
            _channel.SendSetUiLayoutPreviewStateAsync(sessionId, markup, selectedPath, designWidth, designHeight);
    }
}
