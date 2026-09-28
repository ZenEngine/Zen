using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Generated.Cpp;

namespace ZenEditor.Mesh
{
    /// <summary>ブレンドスペースのサンプル 1 件(軸上の位置 + クリップ)。</summary>
    public sealed class AnimBlendSpaceSampleEntry
    {
        [DisplayName("Position")]
        [Description("軸上の位置(例: 速度 m/s)。同じ位置のサンプルは cook エラー")]
        [ZnProperty] public float Position { get; set; }

        [DisplayName("Clip")]
        [ZnProperty] public HardAssetId<AnimClipAsset> Clip { get; set; }

        [DisplayName("Rate")]
        [Description("このクリップの再生速度の倍率(正)")]
        [ZnProperty] public float Rate { get; set; } = 1.0f;
    }

    /// <summary>
    /// ブレンドスペース資産(Docs/Design/AnimBlendSpace.md)。軸(v1 は 1 本)の座標付きのサンプル(クリップ)の集合で、
    /// パラメータの値に応じて両隣のクリップを混ぜる。ロジック(いつ何を再生するか)は持たない = 選択は C# が行う。
    /// cook: 位置の昇順に並べた <c>AnimBlendSpaceProduct</c>。クリップは Hard の依存。
    /// </summary>
    [AssetType(TypeName)]
    public sealed class AnimBlendSpaceAsset : Asset
    {
        /// <summary>アセット型の正典名(C++ ResAnimBlendSpace と一致)。</summary>
        public const string TypeName = "Zen.AnimBlendSpace";

        [DisplayName("Axis Name")]
        [Category("Axis")]
        [Description("軸の表示名(例: Speed)。エディタとデバッグ表示だけに使う")]
        [ZnProperty(EditorOnly = true)]
        public string AxisName { get; set; } = "Speed";

        [DisplayName("Axis Min")]
        [Category("Axis")]
        [Description("エディタでの軸の表示範囲(評価の範囲はサンプルの両端)")]
        [ZnProperty(EditorOnly = true)]
        public float AxisMin { get; set; }

        [DisplayName("Axis Max")]
        [Category("Axis")]
        [ZnProperty(EditorOnly = true)]
        public float AxisMax { get; set; } = 5.0f;

        [DisplayName("Samples")]
        [Category("Samples")]
        [ZnProperty]
        public List<AnimBlendSpaceSampleEntry> Samples { get; set; } = new();

        [DisplayName("Parameter Smoothing")]
        [Category("Playback")]
        [Description("パラメータの追従の時定数(秒)。0 = 即時。急な入力の変化で重みが跳ばないようにする")]
        [ZnProperty]
        public float ParameterSmoothing { get; set; }

        [DisplayName("Scale Rate To Match Speed")]
        [Category("Playback")]
        [Description("軸を速度(m/s)と見なし、混ぜた結果の移動速度がパラメータに合うよう再生速度を掛ける(足の滑りを減らす)")]
        [ZnProperty]
        public bool ScaleRateToMatchSpeed { get; set; }

        [DisplayName("Rate Scale Min")]
        [Category("Playback")]
        [ZnProperty]
        public float RateScaleMin { get; set; } = 0.5f;

        [DisplayName("Rate Scale Max")]
        [Category("Playback")]
        [ZnProperty]
        public float RateScaleMax { get; set; } = 2.0f;
    }

    /// <summary>"New > Anim Blend Space"。</summary>
    public sealed class AnimBlendSpaceFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new AnimBlendSpaceAsset();
    }

    /// <summary>
    /// ブレンドスペースを cook する: 編集表現 → <c>AnimBlendSpaceProduct</c>(ZPRB)。
    /// <list type="bullet">
    ///   <item>サンプルは位置の昇順に並べる。クリップ未設定・同じ位置・有限でない値・rate が正でないものはエラー
    ///   (ランタイムのロードも同じ条件で拒否する = cook で先に止める)。</item>
    ///   <item>倍率の上下限・追従の時定数は安全な値へ直して警告する。</item>
    ///   <item>クリップは Hard の依存(ブレンドスペースを読むとクリップも読まれる = cook の閉包に入る)。</item>
    /// </list>
    /// </summary>
    public sealed class AnimBlendSpaceCooker : AssetCooker<AnimBlendSpaceAsset>
    {
        public override string CacheStamp => $"AnimBlendSpaceCooker/1/{AnimBlendSpaceProductWriter.ProductVersion:X8}";

        public AnimBlendSpaceCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(AnimBlendSpaceAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var errors = new List<string>();
            var warnings = new List<string>();
            AnimBlendSpaceProductWriter? writer = Build(asset, errors, warnings);
            if (writer == null)
            {
                return AssetCookResult.Fail(errors.ToArray());
            }
            byte[] payload = writer.Build();
            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = AnimBlendSpaceProductWriter.ProductVersion,
                IsProduct = true,
            };
            List<AssetId> dependencies = Dependencies(asset);
            header.Imports.AddRange(dependencies.Select(static d => new AssetImport(d, AssetRefKind.Hard)));

            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(dependencies, warnings.ToArray());
        }

        /// <summary>サンプルのクリップ(重複なし・出現順)。</summary>
        public static List<AssetId> Dependencies(AnimBlendSpaceAsset asset)
        {
            var result = new List<AssetId>();
            var seen = new HashSet<AssetId>();
            foreach (AnimBlendSpaceSampleEntry sample in asset.Samples)
            {
                AssetId clip = sample.Clip.Value;
                if (clip.IsValid && seen.Add(clip))
                {
                    result.Add(clip);
                }
            }
            return result;
        }

        /// <summary>
        /// 編集表現 → product writer(ファイル I/O なし。テストがここを共有する)。検査に失敗したら errors を埋めて null。
        /// 資産は書き換えない。
        /// </summary>
        public static AnimBlendSpaceProductWriter? Build(AnimBlendSpaceAsset asset, List<string> errors, List<string> warnings)
        {
            var samples = new List<AnimBlendSpaceSampleEntry>();
            for (int i = 0; i < asset.Samples.Count; i++)
            {
                AnimBlendSpaceSampleEntry? sample = asset.Samples[i];
                if (sample == null)
                {
                    continue;
                }
                if (!sample.Clip.IsValid)
                {
                    errors.Add($"サンプル {i}(位置 {sample.Position}): クリップが設定されていません。");
                    continue;
                }
                if (!float.IsFinite(sample.Position))
                {
                    errors.Add($"サンプル {i}: 位置が有限の値ではありません。");
                    continue;
                }
                if (!float.IsFinite(sample.Rate) || sample.Rate <= 0.0f)
                {
                    errors.Add($"サンプル {i}(位置 {sample.Position}): Rate は正の値にしてください(今 {sample.Rate})。");
                    continue;
                }
                samples.Add(sample);
            }
            if (samples.Count == 0 && errors.Count == 0)
            {
                errors.Add("サンプルがありません(1 つ以上必要です)。");
            }
            samples.Sort(static (a, b) => a.Position.CompareTo(b.Position));
            for (int i = 1; i < samples.Count; i++)
            {
                if (samples[i].Position == samples[i - 1].Position)
                {
                    errors.Add($"位置 {samples[i].Position} のサンプルが複数あります(重みが定まりません)。");
                }
            }
            if (errors.Count > 0)
            {
                return null;
            }

            float smoothing = asset.ParameterSmoothing;
            if (!float.IsFinite(smoothing) || smoothing < 0.0f)
            {
                warnings.Add($"Parameter Smoothing {smoothing} は無効なので 0(即時)として cook しました。");
                smoothing = 0.0f;
            }
            float rateMin = asset.RateScaleMin;
            float rateMax = asset.RateScaleMax;
            if (!float.IsFinite(rateMin) || !float.IsFinite(rateMax) || rateMin <= 0.0f || rateMin > rateMax)
            {
                warnings.Add($"Rate Scale の範囲 [{rateMin}, {rateMax}] は無効なので [0.5, 2] として cook しました。");
                rateMin = 0.5f;
                rateMax = 2.0f;
            }

            var writer = new AnimBlendSpaceProductWriter
            {
                Dimensions = 1,
                ParameterSmoothing = smoothing,
                Flags = (byte)(asset.ScaleRateToMatchSpeed ? 1 : 0),
                RateScaleMin = rateMin,
                RateScaleMax = rateMax,
            };
            foreach (AnimBlendSpaceSampleEntry sample in samples)
            {
                writer.Samples.Add(new AnimBlendSpaceSampleData
                {
                    Clip = sample.Clip.Value,
                    Position = sample.Position,
                    Rate = sample.Rate,
                });
            }
            return writer;
        }
    }
}
