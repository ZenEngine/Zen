using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;
using ZenEditor.Curve;

namespace ZenEditor.CurveEditor.Document
{
    /// <summary>1 回の編集(Undo 1 件)。前後は資産全体のスナップショット。</summary>
    public sealed record CurveAssetEdit(string Label, CurveAssetSnapshot Before, CurveAssetSnapshot After);

    /// <summary>資産の編集可能な中身の深いコピー(Undo の単位)。カーブ資産は小さいので全体で十分。</summary>
    public sealed class CurveAssetSnapshot
    {
        private CurveAssetSnapshot(uint rateNumerator, uint rateDenominator, List<CurveAssetChannel> channels)
        {
            RateNumerator = rateNumerator;
            RateDenominator = rateDenominator;
            Channels = channels;
        }

        public uint RateNumerator { get; }
        public uint RateDenominator { get; }
        public IReadOnlyList<CurveAssetChannel> Channels { get; }

        public static CurveAssetSnapshot Take(CurveAssetBase asset) =>
            new(asset.RateNumerator, asset.RateDenominator, asset.Channels.Select(c => c.Clone()).ToList());

        public void ApplyTo(CurveAssetBase asset)
        {
            asset.RateNumerator = RateNumerator;
            asset.RateDenominator = RateDenominator;
            asset.Channels = Channels.Select(c => c.Clone()).ToList();
        }

        public bool SameAs(CurveAssetSnapshot other)
        {
            if (RateNumerator != other.RateNumerator || RateDenominator != other.RateDenominator || Channels.Count != other.Channels.Count)
            {
                return false;
            }
            for (int c = 0; c < Channels.Count; c++)
            {
                CurveAssetChannel a = Channels[c];
                CurveAssetChannel b = other.Channels[c];
                if (a.PreExtrapolation != b.PreExtrapolation || a.PostExtrapolation != b.PostExtrapolation || a.Keys.Count != b.Keys.Count)
                {
                    return false;
                }
                for (int i = 0; i < a.Keys.Count; i++)
                {
                    CurveAssetKey x = a.Keys[i];
                    CurveAssetKey y = b.Keys[i];
                    if (x.Tick != y.Tick || x.Value != y.Value || x.InSlope != y.InSlope || x.OutSlope != y.OutSlope
                        || x.Interpolation != y.Interpolation || x.TangentMode != y.TangentMode
                        || x.Weights != y.Weights || x.InWeight != y.InWeight || x.OutWeight != y.OutWeight)
                    {
                        return false;
                    }
                }
            }
            return true;
        }
    }

    /// <summary>
    /// カーブ資産エディタのドキュメント(UI 非依存)。
    /// <list type="bullet">
    ///   <item>編集中の真実はチャンネルごとの <see cref="FloatCurve"/>(<see cref="Curves"/> のトラック)。保存・cook・スナップショットの
    ///   直前に <see cref="Capture"/> で資産へ書き戻す。キー Id は読み込み時に振り直す(保存しない)。</item>
    ///   <item>Undo: 1 ジェスチャ(CurveEditorState の EditStarted/EditEnded)または <see cref="Mutate"/> ごとに全体スナップショットを
    ///   前後で取り、差分があれば <see cref="EditCommitted"/> を出す。ホスト(VM)が IUndoRedo へ積む。</item>
    /// </list>
    /// </summary>
    public sealed class CurveAssetDocument
    {
        private readonly FloatCurve[] _channels;
        private CurveAssetSnapshot? _gestureBefore;
        private bool _restoring;

        public CurveAssetDocument(CurveAssetBase asset)
        {
            Asset = asset;
            asset.EnsureShape();
            (uint num, uint den) = asset.EffectiveRate;
            Rate = new TimeRate(num, den);
            Time = new TimeViewport { Rate = Rate, DisplayMode = TimeDisplayMode.Seconds };
            Curves = new CurveEditorState(Time);
            _channels = new FloatCurve[asset.ChannelCount];
            for (int c = 0; c < _channels.Length; c++)
            {
                _channels[c] = new FloatCurve(Rate) { SupportsWeightedTangents = true };
                Curves.AddTrack(_channels[c], asset.ChannelName(c), ColorIndexOf(c));
            }
            LoadCurvesFromAsset();
            Curves.EditStarted += OnEditStarted;
            Curves.EditEnded += c => OnEditEnded(c, "Edit curve");
            FrameAll();
        }

        public CurveAssetBase Asset { get; }
        public TimeRate Rate { get; }
        public TimeViewport Time { get; }
        public CurveEditorState Curves { get; }
        public IReadOnlyList<FloatCurve> Channels => _channels;
        public int ChannelCount => _channels.Length;

        /// <summary>1 回の編集が確定した(Undo 1 件)。</summary>
        public event Action<CurveAssetEdit>? EditCommitted;

        /// <summary>チャンネル構成以外の中身が外から差し替わった(Undo/Redo)。外挿の表示などを同期する。</summary>
        public event Action? Restored;

        /// <summary>カーブパレットの色番号(X/Y/Z/W の軸色。単一チャンネルはアクセント)。</summary>
        private int ColorIndexOf(int channel) => Asset.ChannelCount == 1 ? 4 : channel;

        public string ChannelName(int channel) => Asset.ChannelName(channel);

        /// <summary>チャンネルを秒で評価する(プレビュー帯・テスト用。cook 後のランタイム評価と同じ規則)。</summary>
        public float Evaluate(int channel, double seconds) => _channels[channel].Evaluate(Rate.SecondsToTicks(seconds));

        /// <summary>
        /// 秒位置の表示色(R/G/B/A を線形 → sRGB 8bit。範囲外はクランプ。チャンネルが足りなければ R を流用・A = 1)。
        /// UI に依存しない純関数(サムネイルは背景スレッドで呼ぶ)。プレビュー帯とサムネイルの共通の真実。
        /// </summary>
        public (byte R, byte G, byte B, byte A) DisplayColorAt(double seconds)
        {
            float r = Evaluate(0, seconds);
            float g = ChannelCount > 1 ? Evaluate(1, seconds) : r;
            float b = ChannelCount > 2 ? Evaluate(2, seconds) : r;
            float a = ChannelCount > 3 ? Evaluate(3, seconds) : 1f;
            return (ToByte(LinearToSrgb(r)), ToByte(LinearToSrgb(g)), ToByte(LinearToSrgb(b)), ToByte(a));
        }

        private static double LinearToSrgb(double c)
        {
            c = Math.Clamp(c, 0, 1);
            return c <= 0.0031308 ? c * 12.92 : 1.055 * Math.Pow(c, 1 / 2.4) - 0.055;
        }

        private static byte ToByte(double v) => (byte)Math.Round(Math.Clamp(v, 0, 1) * 255);

        // ---- 読み込み / 書き戻し ----

        private void LoadCurvesFromAsset()
        {
            for (int c = 0; c < _channels.Length; c++)
            {
                CurveAssetChannel ch = Asset.Channels[c];
                _channels[c].Load(ToCurveKeys(ch), (CurveExtrapolation)ch.PreExtrapolation, (CurveExtrapolation)ch.PostExtrapolation);
            }
        }

        private static IEnumerable<CurveKey> ToCurveKeys(CurveAssetChannel channel)
        {
            uint id = 1;
            foreach (CurveAssetKey k in channel.Keys.OrderBy(k => k.Tick))
            {
                yield return new CurveKey(id++, k.Tick, k.Value, (CurveInterpolation)k.Interpolation, (TangentMode)k.TangentMode, k.InSlope, k.OutSlope,
                    (TangentWeight)k.Weights, k.InWeight, k.OutWeight);
            }
        }

        /// <summary>カーブの内容を資産へ写す(保存・cook・スナップショットの直前に呼ぶ)。</summary>
        public void Capture()
        {
            for (int c = 0; c < _channels.Length; c++)
            {
                FloatCurve curve = _channels[c];
                var channel = new CurveAssetChannel
                {
                    PreExtrapolation = (CurveAssetExtrapolation)curve.PreExtrapolation,
                    PostExtrapolation = (CurveAssetExtrapolation)curve.PostExtrapolation,
                };
                foreach (CurveKey k in curve.Keys)
                {
                    channel.Keys.Add(new CurveAssetKey
                    {
                        Tick = k.Tick,
                        Value = k.Value,
                        InSlope = k.InSlope,
                        OutSlope = k.OutSlope,
                        Interpolation = (CurveAssetInterpolation)k.Interpolation,
                        TangentMode = (CurveAssetTangentMode)k.TangentMode,
                        Weights = (CurveAssetTangentWeight)k.Weights,
                        InWeight = k.InWeight,
                        OutWeight = k.OutWeight,
                    });
                }
                Asset.Channels[c] = channel;
            }
        }

        // ---- スナップショット / Undo ----

        public CurveAssetSnapshot Snapshot()
        {
            Capture();
            return CurveAssetSnapshot.Take(Asset);
        }

        /// <summary>スナップショットへ戻し、カーブを読み直す(トラック構成と表示範囲はそのまま)。</summary>
        public void Restore(CurveAssetSnapshot snapshot)
        {
            _restoring = true;
            try
            {
                snapshot.ApplyTo(Asset);
                Asset.EnsureShape();
                LoadCurvesFromAsset();
            }
            finally
            {
                _restoring = false;
            }
            Restored?.Invoke();
        }

        private void OnEditStarted()
        {
            if (_restoring) { return; }
            _gestureBefore ??= Snapshot();
        }

        private void OnEditEnded(bool cancelled, string label)
        {
            CurveAssetSnapshot? before = _gestureBefore;
            _gestureBefore = null;
            if (before == null || cancelled || _restoring) { return; }
            Commit(label, before);
        }

        private void Commit(string label, CurveAssetSnapshot before)
        {
            CurveAssetSnapshot after = Snapshot();
            if (after.SameAs(before)) { return; }
            EditCommitted?.Invoke(new CurveAssetEdit(label, before, after));
        }

        /// <summary>ジェスチャ以外の操作を 1 回の編集として行う(前後スナップショットで Undo 可能。差分なしは積まない)。</summary>
        public void Mutate(string label, Action action)
        {
            CurveAssetSnapshot before = Snapshot();
            action();
            Commit(label, before);
        }

        // ---- 操作 ----

        public CurveExtrapolation PreExtrapolationOf(int channel) => _channels[channel].PreExtrapolation;

        public CurveExtrapolation PostExtrapolationOf(int channel) => _channels[channel].PostExtrapolation;

        /// <summary>チャンネルの外挿を変える(<paramref name="channel"/> &lt; 0 = 全チャンネル)。</summary>
        public void SetExtrapolation(int channel, CurveExtrapolation? pre, CurveExtrapolation? post)
        {
            Mutate("Set extrapolation", () =>
            {
                for (int c = 0; c < _channels.Length; c++)
                {
                    if (channel >= 0 && c != channel) { continue; }
                    if (pre.HasValue) { _channels[c].PreExtrapolation = pre.Value; }
                    if (post.HasValue) { _channels[c].PostExtrapolation = post.Value; }
                }
            });
        }

        public bool IsChannelVisible(int channel) => Curves.Tracks[channel].IsVisible;

        /// <summary>表示の切り替え(編集ではない = Undo に積まない)。</summary>
        public void SetChannelVisible(int channel, bool visible) => Curves.SetTrackVisible(channel, visible);

        /// <summary>全キーが収まるように両軸を合わせる(キーが無ければ 0..1 秒 × 0..1)。</summary>
        public void FrameAll()
        {
            if (!Curves.FrameAll())
            {
                Time.SetRange(Rate.SecondsToTicks(-0.05), Rate.SecondsToTicks(1.05));
                Curves.Values.SetRange(-0.1, 1.1);
            }
        }
    }
}
