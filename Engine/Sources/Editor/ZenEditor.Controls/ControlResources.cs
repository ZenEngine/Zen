using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Styling;

namespace ZenEditor.Controls
{
    /// <summary>
    /// ZenEditor.Controls のテーマ基盤(コード側の 1 箇所)。
    /// <list type="bullet">
    ///   <item><see cref="Ensure"/>: ブラシ既定値(<c>Themes/ControlResources.axaml</c>)を、ホストが同名キーを
    ///   定義していないときだけ <see cref="Application.Resources"/> へ挿す。ホスト定義があるときは何もしないので
    ///   App のパレット上書きを影で隠さない。</item>
    ///   <item><see cref="LoadTheme"/>: 各コントロールの既定 ControlTheme を <c>Themes/&lt;Name&gt;.axaml</c> から
    ///   遅延ロードする(コントロールが ctor で自分の Theme に設定 = ホストのリソース登録不要)。</item>
    /// </list>
    /// </summary>
    public static class ControlResources
    {
        /// <summary>ホストが定義しているかの判定に使う代表キー。</summary>
        public const string ProbeKey = "ZenControlsForegroundBrush";

        private static readonly object s_gate = new();
        // 登録済みの Application(ヘッドレステストは Application を作り直すので、bool ではなく実体で覚える)。
        private static readonly WeakReference<Application> s_ensuredApp = new(null!);
        private static readonly Dictionary<Type, ControlTheme> s_themes = new();

        /// <summary>ブラシ既定値を必要なときだけ Application へ登録する(冪等・UI スレッド)。</summary>
        public static void Ensure()
        {
            Application? app = Application.Current;
            if (app == null)
            {
                return; // デザイナ/未初期化。次回また試す。
            }
            lock (s_gate)
            {
                if (s_ensuredApp.TryGetTarget(out Application? done) && ReferenceEquals(done, app))
                {
                    return;
                }
                if (!app.TryGetResource(ProbeKey, app.ActualThemeVariant, out _))
                {
                    var defaults = (ResourceDictionary)AvaloniaXamlLoader.Load(
                        new Uri("avares://ZenEditor.Controls/Themes/ControlResources.axaml"));
                    app.Resources.MergedDictionaries.Add(defaults);
                }
                s_ensuredApp.SetTarget(app);
            }
        }

        /// <summary><c>avares://ZenEditor.Controls/Themes/{name}.axaml</c> の ControlTheme(遅延ロード・共有)。</summary>
        public static ControlTheme LoadTheme(Type controlType, string name)
        {
            lock (s_gate)
            {
                if (!s_themes.TryGetValue(controlType, out ControlTheme? theme))
                {
                    var dict = (ResourceDictionary)AvaloniaXamlLoader.Load(
                        new Uri($"avares://ZenEditor.Controls/Themes/{name}.axaml"));
                    theme = (ControlTheme)dict[controlType]!;
                    s_themes[controlType] = theme;
                }
                return theme;
            }
        }
    }
}
