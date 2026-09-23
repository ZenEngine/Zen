using System.Collections.Generic;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Curve.Cook
{
    /// <summary>
    /// カーブ資産(3 型共通)を cook する: 編集表現 → 平坦な <c>CurveProduct</c>(ZPRB)。
    /// <list type="bullet">
    ///   <item>チャンネル数は型に合わせる(<see cref="CurveAssetBase.EnsureShape"/>)。ランタイムは型と本数の不一致を拒否する。</item>
    ///   <item>キーは tick 昇順・同時刻は後勝ちで正規化(編集表現側の保証に頼らない)。</item>
    ///   <item>レート 0 は既定(1000/1)へ直して警告する。参照(Import)は無い。</item>
    /// </list>
    /// </summary>
    public sealed class CurveCooker : AssetCooker<CurveAssetBase>
    {
        /// <summary>変換閉包 = この cooker のコード + product レイアウト。レイアウトが変わると自動で stale になる。</summary>
        public override string CacheStamp => $"CurveCooker/1/{CurveProductWriter.ProductVersion:X8}";

        public CurveCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(CurveAssetBase asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var warnings = new List<string>();
            byte[] payload = Build(asset, warnings).Build();

            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = CurveProductWriter.ProductVersion,
                IsProduct = true,
            };
            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(warnings.ToArray());
        }

        /// <summary>編集表現 → product writer(ファイル I/O なし。テストがここを共有する)。資産は書き換えない。</summary>
        public static CurveProductWriter Build(CurveAssetBase asset, List<string> warnings)
        {
            (uint num, uint den) = asset.EffectiveRate;
            if (asset.RateNumerator == 0 || asset.RateDenominator == 0)
            {
                warnings.Add($"レートが 0 なので {num}/{den} として cook しました。");
            }
            var w = new CurveProductWriter { RateNumerator = num, RateDenominator = den };

            for (int c = 0; c < asset.ChannelCount; c++)
            {
                CurveAssetChannel? channel = c < asset.Channels.Count ? asset.Channels[c] : null;
                uint keyStart = (uint)w.Keys.Count;
                var byTick = new SortedDictionary<long, CurveAssetKey>();
                if (channel?.Keys != null)
                {
                    foreach (CurveAssetKey k in channel.Keys)
                    {
                        if (k == null) { continue; }
                        if (byTick.ContainsKey(k.Tick)) { warnings.Add($"チャンネル {asset.ChannelName(c)}: tick {k.Tick} のキーが重複しています(後勝ち)。"); }
                        byTick[k.Tick] = k;
                    }
                }
                foreach (CurveAssetKey k in byTick.Values)
                {
                    w.Keys.Add(new CurveProductKeyData
                    {
                        Tick = k.Tick,
                        Value = k.Value,
                        TanIn = k.InSlope,
                        TanOut = k.OutSlope,
                        Interp = k.Interpolation <= CurveAssetInterpolation.Cubic ? (byte)k.Interpolation : (byte)CurveAssetInterpolation.Cubic,
                        WeightMode = (byte)(k.Weights & CurveAssetTangentWeight.Both),
                        TanInWeight = SanitizeWeight(k.InWeight),
                        TanOutWeight = SanitizeWeight(k.OutWeight),
                    });
                }
                w.Channels.Add(new CurveProductChannelData
                {
                    KeyStart = keyStart,
                    KeyCount = (uint)byTick.Count,
                    PreExtrapolation = ClampExtrapolation(channel?.PreExtrapolation ?? CurveAssetExtrapolation.Constant),
                    PostExtrapolation = ClampExtrapolation(channel?.PostExtrapolation ?? CurveAssetExtrapolation.Constant),
                });
            }
            if (asset.Channels.Count > asset.ChannelCount)
            {
                warnings.Add($"チャンネルが {asset.Channels.Count} 本あります(型の {asset.ChannelCount} 本を超える分は落としました)。");
            }
            return w;
        }

        /// <summary>重み(秒)は非負・有限。区間長での頭打ちは評価側が行う(隣のキーが動いても資産を書き換えずに済む)。</summary>
        private static float SanitizeWeight(float weight) => float.IsFinite(weight) && weight > 0 ? weight : 0;

        private static byte ClampExtrapolation(CurveAssetExtrapolation mode) =>
            mode <= CurveAssetExtrapolation.Oscillate ? (byte)mode : (byte)CurveAssetExtrapolation.Constant;
    }
}
