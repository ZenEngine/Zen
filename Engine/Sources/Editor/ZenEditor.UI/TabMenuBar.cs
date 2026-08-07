using System.Collections.Generic;
using Avalonia.Controls;
using ZenEditor.Extensibility;

namespace ZenEditor.UI
{
    /// <summary>
    /// タブのメニューバー項目を中央レジストリ(IMenuService)から組み立てる共通処理。
    /// 各エディタの BuildMenuBar はこれ 1 呼びに寄せる(区切り線除去も込み)。
    /// </summary>
    public static class TabMenuBar
    {
        /// <summary>
        /// menuId を Build して項目化する。本体未設定(ヘッドレス)や項目ゼロは null = メニュー無し。
        /// source はコマンドの per-window ルーティング文脈(CommandContext.Source)。
        /// </summary>
        public static IReadOnlyList<Control>? Build(string menuId, object? source)
        {
            if (EditorUI.Menus is not { } menus)
            {
                return null;
            }
            var ctx = new CommandContext
            {
                Source = source,
                Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
            };
            var top = new List<MenuNode>();
            foreach (MenuNode n in menus.Build(menuId, ctx))
            {
                if (!n.IsSeparator) { top.Add(n); } // バー直下に区切りは出さない
            }
            return top.Count > 0 ? AvaloniaMenuFactory.BuildItems(top) : null;
        }
    }
}
