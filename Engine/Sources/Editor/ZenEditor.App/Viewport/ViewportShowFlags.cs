using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// 描画機能のショーフラグ(C++ <c>ZnRenderCore/RenderViewSettings.h</c> の <c>ShowFlags</c> ミラー。
    /// ビット値を変えるときは C++ 側と同時に直すこと)。
    ///
    /// 判定は「グローバル r.* CVar AND このフラグ」。CVar がエンジン全体のキルスイッチで、
    /// こちらが「このビューポートだけ切る」口。メインビューポートは <c>viewport.show</c> コマンド、
    /// 4 分割ペインは SetSceneViewportSettings メッセージの showFlags で送る。
    /// </summary>
    [Flags]
    public enum ViewportShowFlags : uint
    {
        None = 0,
        /// <summary>ポストプロセス群の親。落とすと Bloom / 被写界深度 / モーションブラーが止まる。</summary>
        PostProcessing = 1u << 0,
        Bloom = 1u << 1,
        DepthOfField = 1u << 2,
        MotionBlur = 1u << 3,
        /// <summary>TAA / FXAA / 外部アップスケーラ。落とすとジッタ注入も止まる。</summary>
        AntiAliasing = 1u << 4,
        Ssao = 1u << 5,
        Ssr = 1u << 6,
        VolumetricFog = 1u << 7,
        VolumetricClouds = 1u << 8,
        /// <summary>コライダー形状のワイヤ(ボックス/球/カプセル/メッシュコリジョン)。</summary>
        Collision = 1u << 9,
        /// <summary>ライトの影響範囲(減衰球・スポットの外角コーン)。</summary>
        LightGizmos = 1u << 10,
        /// <summary>リフレクションプローブの影響境界・遷移内枠・キャプチャ点。</summary>
        ReflectionProbeGizmos = 1u << 11,
        /// <summary>デカールの投影ボックス。</summary>
        DecalGizmos = 1u << 12,
        /// <summary>プレイヤー開始地点のカプセルと向き矢印。</summary>
        PlayerStartGizmos = 1u << 13,
        /// <summary>スプラインの曲線と制御点・接線のハンドル。</summary>
        SplineGizmos = 1u << 14,
        /// <summary>地形ボリュームの足跡の輪郭。</summary>
        TerrainVolumeGizmos = 1u << 15,

        All = PostProcessing | Bloom | DepthOfField | MotionBlur | AntiAliasing
            | Ssao | Ssr | VolumetricFog | VolumetricClouds
            | Collision | LightGizmos | ReflectionProbeGizmos | DecalGizmos | PlayerStartGizmos | SplineGizmos
            | TerrainVolumeGizmos,

        /// <summary>新しいビューポートの既定 = コリジョン以外 ON(C++ <c>ShowFlags::Default</c>)。</summary>
        Default = All & ~Collision,
    }

    /// <summary>ショーフラグ 1 件のメニュー定義(表示名 + コンソール名 + ビット)。</summary>
    public sealed record ViewportShowFlagInfo(string DisplayName, string ConsoleName, ViewportShowFlags Flag);

    public static class ViewportShowFlagCatalog
    {
        /// <summary>「表示 ▾ ▸ ポストプロセス」に出す項目(順序はメニューの並び)。</summary>
        public static readonly ViewportShowFlagInfo[] PostProcess =
        {
            new("ポストプロセス (全体)", "postprocess", ViewportShowFlags.PostProcessing),
            new("Bloom", "bloom", ViewportShowFlags.Bloom),
            new("被写界深度", "dof", ViewportShowFlags.DepthOfField),
            new("モーションブラー", "motionblur", ViewportShowFlags.MotionBlur),
            new("アンチエイリアス", "aa", ViewportShowFlags.AntiAliasing),
        };

        /// <summary>「表示 ▾ ▸ ライティング機能」に出す項目。</summary>
        public static readonly ViewportShowFlagInfo[] LightingFeatures =
        {
            new("SSAO", "ssao", ViewportShowFlags.Ssao),
            new("SSR (画面空間反射)", "ssr", ViewportShowFlags.Ssr),
            new("ボリューメトリックフォグ", "fog", ViewportShowFlags.VolumetricFog),
            new("ボリューメトリック雲", "clouds", ViewportShowFlags.VolumetricClouds),
        };

        /// <summary>
        /// 「表示 ▾ ▸ コンポーネント可視化」に出す項目(配置ギズモ)。どの個体のぶんを描くかは
        /// ランタイムの visualizer ごとの方針: 置いた物の印(コリジョン・プレイヤー開始地点・スプライン・
        /// 地形ボリューム)は全個体、範囲(ライト・プローブ・デカール)は選択中だけ。コリジョンは既定 OFF。
        /// </summary>
        public static readonly ViewportShowFlagInfo[] ComponentGizmos =
        {
            new("コリジョン", "collision", ViewportShowFlags.Collision),
            new("ライトの範囲", "lightgizmo", ViewportShowFlags.LightGizmos),
            new("リフレクションプローブの範囲", "probegizmo", ViewportShowFlags.ReflectionProbeGizmos),
            new("デカールの範囲", "decalgizmo", ViewportShowFlags.DecalGizmos),
            new("プレイヤー開始地点", "playerstart", ViewportShowFlags.PlayerStartGizmos),
            new("スプライン", "spline", ViewportShowFlags.SplineGizmos),
            new("地形ボリューム", "terrainvolume", ViewportShowFlags.TerrainVolumeGizmos),
        };

        /// <summary>
        /// メニューに出すグループ(カテゴリ表示名 + 項目)。**フラグを足すときはここへ 1 行**で、
        /// メイン/ペインの「表示 ▾」・再送(PushShowFlags)・テストの網羅が全部追従する。
        /// </summary>
        public static readonly (string Category, ViewportShowFlagInfo[] Items)[] Groups =
        {
            ("ポストプロセス", PostProcess),
            ("ライティング機能", LightingFeatures),
            ("コンポーネント可視化", ComponentGizmos),
        };

        /// <summary>全グループの項目を平坦に並べたもの(順序は Groups の並び)。</summary>
        public static IEnumerable<ViewportShowFlagInfo> AllItems =>
            Groups.SelectMany(g => g.Items);
    }
}
