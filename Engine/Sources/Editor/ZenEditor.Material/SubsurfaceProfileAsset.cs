using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Generated.Cpp;
using ZenEditor.Mathematics;

namespace ZenEditor.Material
{
    /// <summary>拡散距離の指定方法(Docs/Design/SubsurfaceScattering.md §8.6)。</summary>
    public enum SubsurfaceScatterMode
    {
        /// <summary>拡散距離を直接指定する(Scatter Radius と Scatter Color)。</summary>
        ScatterRadius = 0,

        /// <summary>平均自由行程(色と距離)と代表アルベドから拡散距離を求める。</summary>
        MeanFreePath = 1,
    }

    /// <summary>アルベドの掛け方(C++ kSubsurfaceAlbedoMode* と一致)。</summary>
    public enum SubsurfaceAlbedoMode
    {
        /// <summary>ぼかした放射照度にアルベドを掛ける(テクスチャの細部がぼけない)。</summary>
        Post = 0,

        /// <summary>ぼかしの前後に √アルベドを掛ける(毛穴・しみが少し滲む)。</summary>
        PrePost = 1,
    }

    /// <summary>
    /// サブサーフェスのプロファイル資産(Docs/Design/SubsurfaceScattering.md §8.1 / §8.6)。肌・蝋・翡翠などの
    /// 「光のにじみ方」を 1 つにまとめたもので、Shading Model = SubsurfaceProfile のマテリアルが参照する。
    /// 既定値は肌(r.SSS.* の既定と同じ)= 資産を作った直後は、プロファイル無しの Subsurface と同じ見え方になる。
    /// cook: 編集表現 → <c>SubsurfaceProfileProduct</c>(距離はメートル。指定方法の違いは cook が吸収して拡散距離だけを載せる)。
    /// </summary>
    [AssetType(TypeName)]
    public sealed partial class SubsurfaceProfileAsset : Asset
    {
        /// <summary>アセット型の正典名(C++ ResSubsurfaceProfile::kTypeName と一致)。</summary>
        public const string TypeName = "Zen.SubsurfaceProfile";

        /// <summary>
        /// プロジェクト内に置ける数の上限。ランタイムの枠の表(C++ SubsurfaceProfileTable)は 256 枠で、枠 0 は既定の
        /// プロファイルなので、資産は 255 個まで。枠番号は G-Buffer の 8bit へそのまま書く。
        /// </summary>
        public const int MaxAssetsPerProject = 255;

        [ObservableProperty]
        [DisplayName("Scatter Mode")]
        [Category("Scattering")]
        [ZnProperty]
        public partial SubsurfaceScatterMode ScatterMode { get; set; } = SubsurfaceScatterMode.ScatterRadius;

        /// <summary>最も深く散乱するチャネルの拡散距離(cm)。ScatterRadius のとき使う。</summary>
        [ObservableProperty]
        [DisplayName("Scatter Radius (cm)")]
        [Category("Scattering")]
        [ZnProperty]
        public partial float ScatterRadiusCm { get; set; } = 0.3f;

        /// <summary>チャネルごとの拡散距離の比(最大成分で正規化して使う)。ScatterRadius のとき使う。</summary>
        [ObservableProperty]
        [DisplayName("Scatter Color")]
        [Category("Scattering")]
        [ZnProperty]
        public partial LinearColor ScatterColor { get; set; } = new(1.0f, 0.35f, 0.2f, 1.0f);

        /// <summary>平均自由行程の色(チャネルごとの比)。MeanFreePath のとき使う。</summary>
        [ObservableProperty]
        [DisplayName("Mean Free Path Color")]
        [Category("Scattering")]
        [ZnProperty]
        public partial LinearColor MeanFreePathColor { get; set; } = new(1.0f, 0.35f, 0.2f, 1.0f);

        /// <summary>平均自由行程の距離(cm)。色 × 距離がチャネルごとの平均自由行程。MeanFreePath のとき使う。</summary>
        [ObservableProperty]
        [DisplayName("Mean Free Path Distance (cm)")]
        [Category("Scattering")]
        [ZnProperty]
        public partial float MeanFreePathDistanceCm { get; set; } = 1.05f;

        /// <summary>
        /// 代表アルベド(MeanFreePath の式に使う)。画素のアルベドではなくプロファイルの代表値
        /// (画素ごとに変えると、テクスチャの模様でぼけ幅が揺れる)。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Surface Albedo")]
        [Category("Scattering")]
        [ZnProperty]
        public partial LinearColor SurfaceAlbedo { get; set; } = new(0.33f, 0.33f, 0.33f, 1.0f);

        /// <summary>境界の色(0 = 有効な重みだけで正規化。上げるほど境界の画素が自分の色に寄る)。</summary>
        [ObservableProperty]
        [DisplayName("Boundary Color Bleed")]
        [Category("Scattering")]
        [ZnProperty]
        public partial LinearColor BoundaryColorBleed { get; set; } = new(0.0f, 0.0f, 0.0f, 1.0f);

        [ObservableProperty]
        [DisplayName("Albedo Mode")]
        [Category("Scattering")]
        [ZnProperty]
        public partial SubsurfaceAlbedoMode AlbedoMode { get; set; } = SubsurfaceAlbedoMode.Post;

        /// <summary>背面光の透過の強さ(0 = 透過なし)。</summary>
        [ObservableProperty]
        [DisplayName("Transmission")]
        [Category("Transmission")]
        [ZnProperty]
        public partial float Transmission { get; set; } = 1.0f;

        /// <summary>厚みピン 1.0 に対応する実距離(cm)。</summary>
        [ObservableProperty]
        [DisplayName("Thickness Scale (cm)")]
        [Category("Transmission")]
        [ZnProperty]
        public partial float ThicknessScaleCm { get; set; } = 2.0f;

        /// <summary>シャドウマップの深度差から求める厚みの倍率(0 = 使わず厚みピンだけ)。</summary>
        [ObservableProperty]
        [DisplayName("Shadow Thickness")]
        [Category("Transmission")]
        [ZnProperty]
        public partial float ShadowThickness { get; set; } = 1.0f;

        /// <summary>透過光の色の補正。</summary>
        [ObservableProperty]
        [DisplayName("Transmission Tint")]
        [Category("Transmission")]
        [ZnProperty]
        public partial LinearColor TransmissionTint { get; set; } = new(1.0f, 1.0f, 1.0f, 1.0f);

        /// <summary>透過の前方散乱ローブの法線の歪み。</summary>
        [ObservableProperty]
        [DisplayName("Transmission Normal Scale")]
        [Category("Transmission")]
        [ZnProperty]
        public partial float TransmissionNormalScale { get; set; } = 0.3f;

        /// <summary>二層鏡面: 鋭い方のローブの粗さ倍率。</summary>
        [ObservableProperty]
        [DisplayName("Roughness 0")]
        [Category("Specular")]
        [ZnProperty]
        public partial float Roughness0 { get; set; } = 0.75f;

        /// <summary>二層鏡面: 広い方のローブの粗さ倍率。</summary>
        [ObservableProperty]
        [DisplayName("Roughness 1")]
        [Category("Specular")]
        [ZnProperty]
        public partial float Roughness1 { get; set; } = 1.3f;

        /// <summary>二層鏡面: 広い方のローブの重み(0 = 単層)。</summary>
        [ObservableProperty]
        [DisplayName("Lobe Mix")]
        [Category("Specular")]
        [ZnProperty]
        public partial float LobeMix { get; set; } = 0.85f;
    }

    /// <summary>"New > Subsurface Profile"。</summary>
    public sealed class SubsurfaceProfileFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new SubsurfaceProfileAsset();
    }

    /// <summary>
    /// サブサーフェスのプロファイルを cook する: 編集表現 → <c>SubsurfaceProfileProduct</c>(ZPRB)。
    /// 単位を cm → m に直し、指定方法(拡散距離を直接 / 平均自由行程)から Burley の拡散距離を求める。参照(Import)は無い。
    /// </summary>
    public sealed class SubsurfaceProfileCooker : AssetCooker<SubsurfaceProfileAsset>
    {
        // 版 2(2026-10-07): 既定の拡散距離 1.2 → 0.3cm。既定値は資産に保存されないので、旧版で cook した結果を使い回さない。
        public override string CacheStamp => $"SubsurfaceProfileCooker/2/{SubsurfaceProfileProductWriter.ProductVersion:X8}";

        public SubsurfaceProfileCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(SubsurfaceProfileAsset asset, AssetCookContext context)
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
                SchemaVersion = SubsurfaceProfileProductWriter.ProductVersion,
                IsProduct = true,
            };
            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(warnings.ToArray());
        }

        /// <summary>
        /// 平均自由行程 ℓ と代表アルベド A から Burley の拡散距離 d を求める: d = ℓ / s(A)、s(A) = 3.5 + 100 (A − 0.33)^4
        /// (Christensen-Burley 2015 の拡散平均自由行程の当てはめ式)。C++ の BurleyDiffusionDistanceFromMeanFreePath
        /// (Renderer/Private/Lighting/SubsurfaceKernel.h)と同じ式・同じ丸め方。
        /// </summary>
        public static float DiffusionDistanceFromMeanFreePath(float meanFreePath, float albedo)
        {
            float a = Math.Clamp(albedo, 0.0f, 1.0f) - 0.33f;
            float s = 3.5f + 100.0f * a * a * a * a;
            return Math.Max(meanFreePath, 0.0f) / s;
        }

        /// <summary>編集表現 → product writer(ファイル I/O なし。テストがここを共有する)。</summary>
        public static SubsurfaceProfileProductWriter Build(SubsurfaceProfileAsset asset, List<string> warnings)
        {
            const float cmToMeters = 0.01f;
            float dR;
            float dG;
            float dB;
            if (asset.ScatterMode == SubsurfaceScatterMode.MeanFreePath)
            {
                float distance = Sanitize(asset.MeanFreePathDistanceCm, 1.05f, "Mean Free Path Distance", warnings) * cmToMeters;
                dR = DiffusionDistanceFromMeanFreePath(Channel(asset.MeanFreePathColor.R) * distance, asset.SurfaceAlbedo.R);
                dG = DiffusionDistanceFromMeanFreePath(Channel(asset.MeanFreePathColor.G) * distance, asset.SurfaceAlbedo.G);
                dB = DiffusionDistanceFromMeanFreePath(Channel(asset.MeanFreePathColor.B) * distance, asset.SurfaceAlbedo.B);
            }
            else
            {
                // 色は「チャネルごとの比」。最大成分で正規化して、Scatter Radius が最も深いチャネルの距離になるようにする。
                float radius = Sanitize(asset.ScatterRadiusCm, 0.3f, "Scatter Radius", warnings) * cmToMeters;
                float r = Channel(asset.ScatterColor.R);
                float g = Channel(asset.ScatterColor.G);
                float b = Channel(asset.ScatterColor.B);
                float max = Math.Max(r, Math.Max(g, b));
                if (max <= 0.0f)
                {
                    warnings.Add("Scatter Color が黒です。白として扱いました(全チャネルが同じ距離)。");
                    r = g = b = max = 1.0f;
                }
                dR = radius * r / max;
                dG = radius * g / max;
                dB = radius * b / max;
            }

            return new SubsurfaceProfileProductWriter
            {
                DiffusionDistanceR = dR,
                DiffusionDistanceG = dG,
                DiffusionDistanceB = dB,
                Transmission = Sanitize(asset.Transmission, 1.0f, "Transmission", warnings),
                ThicknessScale = Sanitize(asset.ThicknessScaleCm, 2.0f, "Thickness Scale", warnings) * cmToMeters,
                ShadowThickness = Sanitize(asset.ShadowThickness, 1.0f, "Shadow Thickness", warnings),
                Roughness0 = Sanitize(asset.Roughness0, 0.75f, "Roughness 0", warnings),
                Roughness1 = Sanitize(asset.Roughness1, 1.3f, "Roughness 1", warnings),
                LobeMix = Math.Clamp(Sanitize(asset.LobeMix, 0.85f, "Lobe Mix", warnings), 0.0f, 1.0f),
                BoundaryBleedR = Math.Clamp(Channel(asset.BoundaryColorBleed.R), 0.0f, 1.0f),
                BoundaryBleedG = Math.Clamp(Channel(asset.BoundaryColorBleed.G), 0.0f, 1.0f),
                BoundaryBleedB = Math.Clamp(Channel(asset.BoundaryColorBleed.B), 0.0f, 1.0f),
                TransmissionTintR = Channel(asset.TransmissionTint.R),
                TransmissionTintG = Channel(asset.TransmissionTint.G),
                TransmissionTintB = Channel(asset.TransmissionTint.B),
                TransmissionNormalScale = Math.Clamp(Sanitize(asset.TransmissionNormalScale, 0.3f, "Transmission Normal Scale", warnings), 0.0f, 1.0f),
                AlbedoMode = (byte)asset.AlbedoMode,
            };
        }

        /// <summary>色の成分: 負と NaN は 0 に丸める(ランタイムは有限の非負だけを受け付ける)。</summary>
        private static float Channel(float value) => float.IsFinite(value) ? Math.Max(value, 0.0f) : 0.0f;

        /// <summary>数値欄: NaN / 無限 / 負は既定値へ戻して警告する(黙って 0 にしない)。</summary>
        private static float Sanitize(float value, float fallback, string name, List<string> warnings)
        {
            if (float.IsFinite(value) && value >= 0.0f)
            {
                return value;
            }
            warnings.Add($"{name} の値 {value} が有限の非負ではありません。既定値 {fallback} を使いました。");
            return fallback;
        }
    }
}
