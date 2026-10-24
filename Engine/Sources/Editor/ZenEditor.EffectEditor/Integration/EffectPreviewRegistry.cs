using System.Collections.Generic;
using ZenEditor.EffectEditor.ViewModels;

namespace ZenEditor.EffectEditor.Integration
{
    /// <summary>
    /// 開いている Effect のプレビュー 1 つの状態(UI 非依存のスナップショット)。<see cref="EffectPreviewSession"/> が書き、
    /// Operations(<c>effect.preview-status</c>)が読む。VM は同じ値を表示するだけで、状態の持ち主ではない。
    /// </summary>
    public sealed class EffectPreviewState
    {
        public ulong SessionId { get; internal set; }
        public bool Live { get; internal set; }

        /// <summary>Live の一時 cook をランタイムへ登録した回数。</summary>
        public int LiveRegistrations { get; internal set; }

        /// <summary>Live の最後の結果(null = 問題なし / 未実行)。</summary>
        public string? LiveStatus { get; internal set; }

        public int StatsReceived { get; internal set; }
        public float Time { get; internal set; }
        public uint Restarts { get; internal set; }
        public IReadOnlyList<EffectPartStatsSample> Parts { get; internal set; } = System.Array.Empty<EffectPartStatsSample>();
        public IReadOnlyList<EffectChannelStatsSample> Channels { get; internal set; } = System.Array.Empty<EffectChannelStatsSample>();

        /// <summary>粒のスナップショットを受け取った回数と最新(属性スプレッドシート)。</summary>
        public int SnapshotsReceived { get; internal set; }
        public ZenEditor.Effect.Inspect.EffectParticleSnapshot? LastSnapshot { get; internal set; }
        public bool Paused { get; internal set; }

        /// <summary>粒を読み戻す(引数 = 止める / 再開する / null = そのまま)。セッションが結ぶ(Operations が呼ぶ)。</summary>
        internal System.Action<bool?>? RequestCapture { get; set; }

        /// <summary>今の Part の並びと配置(軽い検査の解析結果。粒を読むのに使う)。セッションが結ぶ。</summary>
        internal System.Func<(IReadOnlyList<string> Names, IReadOnlyList<ZenEditor.Effect.Compile.EffectPartPlan> Plans)>? Layout { get; set; }
    }

    /// <summary>開いている Effect のプレビューの状態の置き場(AssetId ごと)。UI スレッドで読み書きする。</summary>
    public sealed class EffectPreviewRegistry
    {
        private readonly Dictionary<AssetId, EffectPreviewState> _states = new();

        public EffectPreviewState Open(AssetId assetId)
        {
            var state = new EffectPreviewState();
            _states[assetId] = state;
            return state;
        }

        public bool TryGet(AssetId assetId, out EffectPreviewState state) => _states.TryGetValue(assetId, out state!);

        public void Close(AssetId assetId, EffectPreviewState state)
        {
            if (_states.TryGetValue(assetId, out EffectPreviewState? current) && ReferenceEquals(current, state))
            {
                _states.Remove(assetId);
            }
        }
    }
}
