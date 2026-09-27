using System.Net.Sockets;
using System.Threading;

namespace ZenEditor.Ipc
{
    /// <summary>ランタイムの用途(身元 TargetHello の申告。Docs/Design/RuntimeTargets.md §1)。</summary>
    public enum RuntimeTargetPurpose : byte
    {
        Unknown = 0,
        /// <summary>エディタに埋め込まれた編集ビューポート(--embedded)。</summary>
        EditorViewport = 1,
        /// <summary>ゲーム実行(スタンドアロン等)。</summary>
        Game = 2,
    }

    /// <summary>
    /// 接続 1 本 = 1 ターゲット(Docs/Design/RuntimeTargets.md §2 の SessionId 単位)。
    /// 身元は接続直後の TargetHello で確定する。プロセスが再起動すれば別の <see cref="RuntimeTarget"/> になる
    /// (同じ枠へ引き継ぐかは <see cref="LaunchSlot"/> で判断する。同じ Device/用途では決めない)。
    /// </summary>
    public sealed class RuntimeTarget
    {
        private int _connected = 1;

        internal RuntimeTarget(long sessionId, NetworkStream stream)
        {
            SessionId = sessionId;
            Stream = stream;
        }

        /// <summary>接続ごとの番号(このエディタ内で単調増加)。</summary>
        public long SessionId { get; }

        /// <summary>ランタイムのプロセスごとの識別子(起動のたびに新しい)。</summary>
        public string RuntimeInstanceId { get; init; } = string.Empty;

        /// <summary>起動要求の識別子(起動元が --launch= で渡した値。手動起動なら空)。</summary>
        public string LaunchId { get; init; } = string.Empty;

        public RuntimeTargetPurpose Purpose { get; init; }

        /// <summary>--instance-name= の値(空なら未指定)。</summary>
        public string InstanceName { get; init; } = string.Empty;

        public int ProcessId { get; init; }

        public string ProjectDir { get; init; } = string.Empty;

        /// <summary>このエディタが起動した編集ビューポート(シーン同期等の固定の接続先)か。</summary>
        public bool IsEditorViewport { get; internal set; }

        /// <summary>このエディタが起動したものか(LaunchId が自分の発行した値と一致)。</summary>
        public bool LaunchedByThisEditor { get; internal set; }

        /// <summary>起動設定内の枠(例: "Standalone")。このエディタが起動したゲームだけが持つ。</summary>
        public string? LaunchSlot { get; internal set; }

        /// <summary>接続中か(切断後も「選択中の対象」としてしばらく一覧に残る)。</summary>
        public bool IsConnected => Volatile.Read(ref _connected) != 0;

        /// <summary>一覧に出す名前。</summary>
        public string DisplayName
        {
            get
            {
                if (IsEditorViewport)
                {
                    return "Editor";
                }
                if (!string.IsNullOrEmpty(InstanceName))
                {
                    return InstanceName;
                }
                if (!string.IsNullOrEmpty(LaunchSlot))
                {
                    return LaunchSlot;
                }
                string kind = Purpose switch
                {
                    RuntimeTargetPurpose.EditorViewport => "Viewport",
                    RuntimeTargetPurpose.Game => "Game",
                    _ => "Runtime",
                };
                return $"{kind} (pid {ProcessId})";
            }
        }

        public override string ToString() => DisplayName;

        internal NetworkStream Stream { get; }

        internal SemaphoreSlim WriteLock { get; } = new(1, 1);

        /// <summary>編集ビューポートとして確立したときの接続エポック(それ以外は 0)。</summary>
        internal long Epoch { get; set; }

        internal void MarkDisconnected() => Volatile.Write(ref _connected, 0);
    }
}
