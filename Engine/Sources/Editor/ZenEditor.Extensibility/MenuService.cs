using System.Windows.Input;

namespace ZenEditor.Extensibility
{
    public interface IMenuService
    {
        /// <summary>メニュー（または拡張ポイント）を宣言する。表示ラベルは任意。</summary>
        void RegisterMenu(string menuId, string? displayLabel = null);

        /// <summary>指定メニューに項目を追加する。</summary>
        void AddItem(string menuId, MenuItemEntry entry);

        /// <summary>指定メニューを文脈付きで解決し、描画用ノード列を返す。</summary>
        IReadOnlyList<MenuNode> Build(string menuId, MenuContext context);

        /// <summary>項目が追加/変更されたときに発火（UI 再構築用）。</summary>
        event Action? Changed;
    }

    public sealed class MenuService : IMenuService
    {
        private readonly Dictionary<string, List<MenuItemEntry>> _entries = new();
        private readonly Dictionary<string, string?> _labels = new();

        public event Action? Changed;

        public void RegisterMenu(string menuId, string? displayLabel = null)
        {
            if (!_entries.ContainsKey(menuId))
            {
                _entries[menuId] = new List<MenuItemEntry>();
            }
            if (displayLabel != null)
            {
                _labels[menuId] = displayLabel;
            }
        }

        public void AddItem(string menuId, MenuItemEntry entry)
        {
            if (!_entries.TryGetValue(menuId, out List<MenuItemEntry>? list))
            {
                list = new List<MenuItemEntry>();
                _entries[menuId] = list;
            }
            list.Add(entry);
            Changed?.Invoke();
        }

        public IReadOnlyList<MenuNode> Build(string menuId, MenuContext context)
        {
            if (!_entries.TryGetValue(menuId, out List<MenuItemEntry>? list) || list.Count == 0)
            {
                return Array.Empty<MenuNode>();
            }

            // 可視項目のみ。セクションごとにまとめ、セクションは最小 Order 順、
            // セクション内は Order 順で安定ソート。
            var visible = list
                .Where(e => e.IsVisible?.Invoke(context) ?? true)
                .ToList();

            if (visible.Count == 0)
            {
                return Array.Empty<MenuNode>();
            }

            var sections = visible
                .GroupBy(e => e.Section)
                .Select(g => new
                {
                    MinOrder = g.Min(e => e.Order),
                    Items = g.OrderBy(e => e.Order).ToList(),
                })
                .OrderBy(s => s.MinOrder)
                .ToList();

            var nodes = new List<MenuNode>();
            for (int s = 0; s < sections.Count; ++s)
            {
                if (s > 0)
                {
                    nodes.Add(MenuNode.Separator);
                }

                foreach (MenuItemEntry entry in sections[s].Items)
                {
                    nodes.Add(BuildNode(entry, context));
                }
            }

            return nodes;
        }

        private MenuNode BuildNode(MenuItemEntry entry, MenuContext context)
        {
            if (entry.SubMenuId != null)
            {
                return new MenuNode
                {
                    Label = entry.Label,
                    Icon = entry.Icon,
                    IsEnabled = entry.CanExecute?.Invoke(context) ?? true,
                    Children = Build(entry.SubMenuId, context),
                };
            }

            bool enabled = entry.CanExecute?.Invoke(context) ?? true;
            ICommand? command = entry.Execute != null
                ? new MenuCommand(entry.Execute, context, enabled)
                : null;

            return new MenuNode
            {
                Label = entry.Label,
                Icon = entry.Icon,
                IsEnabled = enabled,
                Command = command,
            };
        }

        private sealed class MenuCommand : ICommand
        {
            private readonly Action<MenuContext> _execute;
            private readonly MenuContext _context;
            private readonly bool _canExecute;

            public MenuCommand(Action<MenuContext> execute, MenuContext context, bool canExecute)
            {
                _execute = execute;
                _context = context;
                _canExecute = canExecute;
            }

            public event EventHandler? CanExecuteChanged { add { } remove { } }

            public bool CanExecute(object? parameter) => _canExecute;

            public void Execute(object? parameter) => _execute(_context);
        }
    }
}
