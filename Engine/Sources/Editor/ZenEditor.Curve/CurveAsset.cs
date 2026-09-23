using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Curve
{
    /// <summary>キーから次のキーまでの補間(product の interp と同値。ZenEditor.Controls の CurveInterpolation と同じ並び)。</summary>
    public enum CurveAssetInterpolation : byte
    {
        Constant = 0,
        Linear = 1,
        Cubic = 2,
    }

    /// <summary>傾きの決め方(編集表現だけの概念。cook 後は傾きの数値だけが残る。TangentMode と同じ並び)。</summary>
    public enum CurveAssetTangentMode : byte
    {
        Auto = 0,
        AutoSmooth = 1,
        Flat = 2,
        User = 3,
        Broken = 4,
    }

    /// <summary>重み付きタンジェントの側(フラグ。product の weightMode と同値。TangentWeight と同じ並び)。</summary>
    [Flags]
    public enum CurveAssetTangentWeight : byte
    {
        None = 0,
        In = 1,
        Out = 2,
        Both = In | Out,
    }

    /// <summary>最初のキーより前 / 最後のキーより後の振る舞い(product と同値。CurveExtrapolation と同じ並び)。</summary>
    public enum CurveAssetExtrapolation : byte
    {
        Constant = 0,
        Linear = 1,
        Cycle = 2,
        CycleWithOffset = 3,
        Oscillate = 4,
    }

    /// <summary>
    /// カーブのキー。時刻は int64 tick(資産のレート基準)、傾きは「値 / 秒」(レート変更に耐える)。
    /// 重み(<see cref="InWeight"/>/<see cref="OutWeight"/>)はハンドルの水平長(秒)で、<see cref="Weights"/> の立っている側だけが効く。
    /// </summary>
    public sealed class CurveAssetKey
    {
        [ZnProperty] public long Tick { get; set; }
        [ZnProperty] public float Value { get; set; }
        [ZnProperty] public float InSlope { get; set; }
        [ZnProperty] public float OutSlope { get; set; }
        [ZnProperty] public CurveAssetInterpolation Interpolation { get; set; } = CurveAssetInterpolation.Cubic;
        [ZnProperty] public CurveAssetTangentMode TangentMode { get; set; } = CurveAssetTangentMode.Auto;
        [ZnProperty] public CurveAssetTangentWeight Weights { get; set; }
        [ZnProperty] public float InWeight { get; set; }
        [ZnProperty] public float OutWeight { get; set; }

        public CurveAssetKey Clone() => (CurveAssetKey)MemberwiseClone();
    }

    /// <summary>スカラカーブ 1 本(tick 昇順・同時刻なし。cook が保証し直す)。</summary>
    public sealed class CurveAssetChannel
    {
        [ZnProperty] public List<CurveAssetKey> Keys { get; set; } = new();
        [ZnProperty] public CurveAssetExtrapolation PreExtrapolation { get; set; }
        [ZnProperty] public CurveAssetExtrapolation PostExtrapolation { get; set; }

        public CurveAssetChannel Clone() => new()
        {
            Keys = Keys.ConvertAll(k => k.Clone()),
            PreExtrapolation = PreExtrapolation,
            PostExtrapolation = PostExtrapolation,
        };
    }

    /// <summary>
    /// カーブ資産の共通部(Docs/Design/CurveAsset.md)。<see cref="ChannelCount"/> 本の独立したスカラカーブを持つ。
    /// <list type="bullet">
    ///   <item>時間は int64 tick + 有理レート(既定 1000/1 = 1ms 刻み)。秒はランタイム API の境界で 1 回だけ変換する。</item>
    ///   <item>cook 産物は同じ型 ID の ZPRB(CurveProduct。3 型で共有)。ランタイムはソースを読まない。</item>
    /// </list>
    /// </summary>
    public abstract class CurveAssetBase : Asset
    {
        public const uint DefaultRateNumerator = 1000;

        [ZnProperty] public uint RateNumerator { get; set; } = DefaultRateNumerator;
        [ZnProperty] public uint RateDenominator { get; set; } = 1;
        [ZnProperty] public List<CurveAssetChannel> Channels { get; set; } = new();

        /// <summary>型が決めるチャンネル数(Float=1 / Vector=3 / LinearColor=4)。</summary>
        public abstract int ChannelCount { get; }

        /// <summary>表示名(X/Y/Z・R/G/B/A)。</summary>
        public abstract string ChannelName(int channel);

        /// <summary>有効なレート(0 を含む壊れた値は既定へ)。</summary>
        public (uint Numerator, uint Denominator) EffectiveRate =>
            RateNumerator == 0 || RateDenominator == 0 ? (DefaultRateNumerator, 1u) : (RateNumerator, RateDenominator);

        /// <summary>チャンネル数を型に合わせる(足りなければ空を足し、多ければ切る)。読み込み直後・cook 前に呼ぶ。</summary>
        public void EnsureShape()
        {
            Channels ??= new List<CurveAssetChannel>();
            for (int i = 0; i < Channels.Count; i++)
            {
                Channels[i] ??= new CurveAssetChannel();
                Channels[i].Keys ??= new List<CurveAssetKey>();
            }
            while (Channels.Count < ChannelCount) { Channels.Add(new CurveAssetChannel()); }
            if (Channels.Count > ChannelCount) { Channels.RemoveRange(ChannelCount, Channels.Count - ChannelCount); }
        }

        /// <summary>秒 → tick(有効レート基準・四捨五入)。</summary>
        public long SecondsToTick(double seconds)
        {
            (uint num, uint den) = EffectiveRate;
            return (long)Math.Round(seconds * num / den);
        }

        /// <summary>
        /// 各チャンネルへ (秒, 値) の 2 キーを置く(factory の初期形)。Cubic/Auto で、2 キーの Auto 傾き = 割線を埋めておく
        /// (エディタで開かずに cook しても直線になる)。
        /// </summary>
        protected void SetTwoKeyRamp(double t0, ReadOnlySpan<float> from, double t1, ReadOnlySpan<float> to)
        {
            Channels = new List<CurveAssetChannel>();
            long tick0 = SecondsToTick(t0);
            long tick1 = SecondsToTick(t1);
            for (int c = 0; c < ChannelCount; c++)
            {
                float slope = (float)((to[c] - from[c]) / (t1 - t0));
                Channels.Add(new CurveAssetChannel
                {
                    Keys =
                    {
                        new CurveAssetKey { Tick = tick0, Value = from[c], InSlope = slope, OutSlope = slope },
                        new CurveAssetKey { Tick = tick1, Value = to[c], InSlope = slope, OutSlope = slope },
                    },
                });
            }
        }
    }

    /// <summary>スカラカーブ資産(UE の CurveFloat 相当)。ランタイム = ResCurveFloat。</summary>
    [AssetType("Zen.CurveFloat")]
    public sealed class CurveFloatAsset : CurveAssetBase
    {
        public override int ChannelCount => 1;

        public override string ChannelName(int channel) => "Value";

        public static CurveFloatAsset CreateDefault()
        {
            var asset = new CurveFloatAsset();
            asset.SetTwoKeyRamp(0, [0f], 1, [1f]);
            return asset;
        }
    }

    /// <summary>3 成分カーブ資産(X/Y/Z は独立したキー列。UE の CurveVector 相当)。ランタイム = ResCurveVector。</summary>
    [AssetType("Zen.CurveVector")]
    public sealed class CurveVectorAsset : CurveAssetBase
    {
        private static readonly string[] Names = { "X", "Y", "Z" };

        public override int ChannelCount => 3;

        public override string ChannelName(int channel) => (uint)channel < (uint)Names.Length ? Names[channel] : $"[{channel}]";

        public static CurveVectorAsset CreateDefault()
        {
            var asset = new CurveVectorAsset();
            asset.SetTwoKeyRamp(0, [0f, 0f, 0f], 1, [1f, 1f, 1f]);
            return asset;
        }
    }

    /// <summary>リニア RGBA カーブ資産(R/G/B/A は独立したキー列。UE の CurveLinearColor 相当)。ランタイム = ResCurveLinearColor。</summary>
    [AssetType("Zen.CurveLinearColor")]
    public sealed class CurveLinearColorAsset : CurveAssetBase
    {
        private static readonly string[] Names = { "R", "G", "B", "A" };

        public override int ChannelCount => 4;

        public override string ChannelName(int channel) => (uint)channel < (uint)Names.Length ? Names[channel] : $"[{channel}]";

        /// <summary>黒 → 白(不透明)。</summary>
        public static CurveLinearColorAsset CreateDefault()
        {
            var asset = new CurveLinearColorAsset();
            asset.SetTwoKeyRamp(0, [0f, 0f, 0f, 1f], 1, [1f, 1f, 1f, 1f]);
            return asset;
        }
    }

    /// <summary>"New > Curve Float"(0 → 1 を 1 秒で)。</summary>
    public sealed class CurveFloatFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => CurveFloatAsset.CreateDefault();
    }

    /// <summary>"New > Curve Vector"(0 → (1,1,1) を 1 秒で)。</summary>
    public sealed class CurveVectorFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => CurveVectorAsset.CreateDefault();
    }

    /// <summary>"New > Curve Linear Color"(黒 → 白を 1 秒で)。</summary>
    public sealed class CurveLinearColorFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => CurveLinearColorAsset.CreateDefault();
    }
}
