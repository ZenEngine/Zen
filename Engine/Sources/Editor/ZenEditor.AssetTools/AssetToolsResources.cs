using System;
using System.Collections.Generic;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using Avalonia.Styling;

namespace ZenEditor.AssetTools
{
    /// <summary>
    /// ZenEditor.AssetTools のコントロールが自分の既定 ControlTheme を読む入口
    /// (<c>avares://ZenEditor.AssetTools/Themes/{name}.axaml</c>。ZenEditor.Controls の ControlResources と同じ流儀)。
    /// ホスト App のリソース登録は不要で、ヘッドレステストでもそのまま当たる。
    /// </summary>
    public static class AssetToolsResources
    {
        private static readonly object s_gate = new();
        private static readonly Dictionary<Type, ControlTheme> s_themes = new();

        public static ControlTheme LoadTheme(Type controlType, string name)
        {
            lock (s_gate)
            {
                if (!s_themes.TryGetValue(controlType, out ControlTheme? theme))
                {
                    var dict = (ResourceDictionary)AvaloniaXamlLoader.Load(
                        new Uri($"avares://ZenEditor.AssetTools/Themes/{name}.axaml"));
                    theme = (ControlTheme)dict[controlType]!;
                    s_themes[controlType] = theme;
                }
                return theme;
            }
        }
    }
}
