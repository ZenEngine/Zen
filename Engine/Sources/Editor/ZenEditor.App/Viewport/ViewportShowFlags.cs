using System;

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

        All = PostProcessing | Bloom | DepthOfField | MotionBlur | AntiAliasing
            | Ssao | Ssr | VolumetricFog | VolumetricClouds,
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
    }
}
