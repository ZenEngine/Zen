using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows.Input;

namespace ZenEditor.UI
{
    public interface IMenuService
    {
        /// <summary>メニュー（または拡張ポイント）を宣言する。表示ラベルは任意。</summary>
        void RegisterMenu(string menuId, string? displayLabel = null);

        /// <summary>指定メニューのハンドルを得る（fluent な項目追加用）。menuId は無ければ登録される。</summary>
        IMenuGroup Menu(string menuId);

        /// <summary>指定メニューに項目を追加する（ハンドル <see cref="Menu"/> の下位 API）。</summary>
        void AddItem(string menuId, MenuItemEntry entry);

        /// <summary>
        /// セクションの見出し(区切り線の位置に出すカテゴリ名)。null = 見出しなし(ただの区切り線)。
        /// 見出しのあるセクションは先頭のセクションでも見出しを出す。
        /// </summary>
        void SetSectionTitle(string menuId, string section, string? title);

        /// <summary>
        /// メニュー項目を「開いた時」に動的生成するプロバイダを登録する(静的 <see cref="AddItem"/> と併用可・
        /// Build 時に合流)。作成可能型のように**実行時に列挙**する項目に使い、登録=Contribute 順への依存を無くす。
        /// </summary>
        void RegisterDynamicMenu(string menuId, System.Func<CommandContext, IEnumerable<MenuItemEntry>> provider);

        /// <summary>
        /// パス付きの葉("Rendering/Light/Point Light")を「開いた時」に列挙し、パスの各段をサブメニューとして
        /// 展開する動的メニュー木を <paramref name="rootId"/> に登録する(コンポーネント追加 / 作成メニュー用)。
        /// 下位階層の ID は <c>rootId/フォルダ</c> で、<see cref="Build"/> が同じ木として解決する。
        /// </summary>
        void RegisterDynamicMenuTree(string rootId, System.Func<CommandContext, IEnumerable<MenuTreeItem>> provider,
            string section = "Tree");

        /// <summary>指定メニューを文脈付きで解決し、描画用ノード列を返す。</summary>
        IReadOnlyList<MenuNode> Build(string menuId, CommandContext context);

        /// <summary>項目が追加/変更されたときに発火（UI 再構築用）。</summary>
        event Action? Changed;

        /// <summary>
        /// 項目の**状態**(IsChecked / IsVisible が見る外部状態)が変わったことを知らせ、UI 再構築を促す。
        /// 配置は変わらないがチェック表示だけ更新したい場合に呼ぶ(<see cref="Changed"/> を発火する)。
        /// </summary>
        void Invalidate();
    }

    /// <summary>
    /// メニューの中立描画器。項目は <see cref="CommandId"/> 参照に純化され、
    /// 実体（ラベル/アイコン/実行可否）は <see cref="ICommandRegistry"/>、
    /// ショートカット表示は <see cref="IKeymap"/> から引き当てる。
    /// </summary>
    public sealed class MenuService : IMenuService
    {
        private readonly Dictionary<string, List<MenuItemEntry>> _entries = new();
        private readonly Dictionary<string, Func<CommandContext, IEnumerable<MenuItemEntry>>> _dynamicProviders = new();
        private readonly Dictionary<string, (Func<CommandContext, IEnumerable<MenuTreeItem>> Provider, string Section)> _treeProviders = new();
        private readonly Dictionary<string, string?> _labels = new();
        private readonly Dictionary<(string MenuId, string Section), string> _sectionTitles = new();
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;

        public event Action? Changed;

        public MenuService(ICommandRegistry commands, IKeymap keymap)
        {
            _commands = commands;
            _keymap = keymap;
            // コマンド/バインドが変わればメニューの活性・ショートカット表示も変わる。
            _commands.Changed += () => Changed?.Invoke();
            _keymap.Changed += () => Changed?.Invoke();
        }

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

        public IMenuGroup Menu(string menuId) => new MenuGroup(this, menuId);

        public void Invalidate() => Changed?.Invoke();

        public void RegisterDynamicMenu(string menuId, Func<CommandContext, IEnumerable<MenuItemEntry>> provider)
        {
            _dynamicProviders[menuId] = provider;
            Changed?.Invoke();
        }

        public void RegisterDynamicMenuTree(string rootId, Func<CommandContext, IEnumerable<MenuTreeItem>> provider,
            string section = "Tree")
        {
            _treeProviders[rootId] = (provider, section);
            Changed?.Invoke();
        }

        public void SetSectionTitle(string menuId, string section, string? title)
        {
            if (string.IsNullOrEmpty(title))
            {
                _sectionTitles.Remove((menuId, section));
            }
            else
            {
                _sectionTitles[(menuId, section)] = title;
            }
            Changed?.Invoke();
        }

        public void AddItem(string menuId, MenuItemEntry entry)
        {
            if (!_entries.TryGetValue(menuId, out List<MenuItemEntry>? list))
            {
                list = new List<MenuItemEntry>();
                _entries[menuId] = list;
            }
            // 同一メニュー内の同一 Id は同じ項目の再宣言(複数の貢献が同じサブメニュー入口を口にする等)。
            // 追記ではなく上書きして重複表示させない。配置(Section/Order)は最初の宣言を保持する
            // (後から来た貢献の自動採番で項目が動かないように)。
            int existing = list.FindIndex(e => e.Id == entry.Id);
            if (existing >= 0)
            {
                MenuItemEntry first = list[existing];
                list[existing] = new MenuItemEntry
                {
                    Id = entry.Id,
                    CommandId = entry.CommandId,
                    SubMenuId = entry.SubMenuId,
                    Label = entry.Label ?? first.Label,
                    Icon = entry.Icon ?? first.Icon,
                    Section = first.Section,
                    Order = first.Order,
                    IsVisible = entry.IsVisible ?? first.IsVisible,
                    IsChecked = entry.IsChecked ?? first.IsChecked,
                };
            }
            else
            {
                list.Add(entry);
            }
            Changed?.Invoke();
        }

        public IReadOnlyList<MenuNode> Build(string menuId, CommandContext context)
        {
            _entries.TryGetValue(menuId, out List<MenuItemEntry>? list);
            IEnumerable<MenuItemEntry> declared = list ?? Enumerable.Empty<MenuItemEntry>();

            // 動的メニュー: 開いた時点で項目を生成する(New Asset の作成可能型など。登録=Contribute 順に依存しない)。
            if (_dynamicProviders.TryGetValue(menuId, out Func<CommandContext, IEnumerable<MenuItemEntry>>? provider))
            {
                declared = declared.Concat(provider(context));
            }

            // 動的メニュー木: menuId が木のルートか、その下の階層(rootId/フォルダ)ならその 1 階層分を生成する。
            foreach ((string rootId, (Func<CommandContext, IEnumerable<MenuTreeItem>> treeProvider, string section)) in _treeProviders)
            {
                string? folder = menuId == rootId ? ""
                    : menuId.StartsWith(rootId + "/", StringComparison.Ordinal) ? menuId[(rootId.Length + 1)..]
                    : null;
                if (folder != null)
                {
                    declared = declared.Concat(MenuTree.Entries(rootId, folder, treeProvider(context), section));
                }
            }

            var visible = declared
                .Where(e => e.IsVisible?.Invoke(context) ?? true)
                .ToList();

            if (visible.Count == 0)
            {
                return Array.Empty<MenuNode>();
            }

            // セクションごとにまとめ、セクションは最小 Order 順、セクション内は Order 順で安定ソート。
            var sections = visible
                .GroupBy(e => e.Section)
                .Select(g => new
                {
                    Title = _sectionTitles.GetValueOrDefault((menuId, g.Key)),
                    MinOrder = g.Min(e => e.Order),
                    Items = g.OrderBy(e => e.Order).ToList(),
                })
                .OrderBy(s => s.MinOrder)
                .ToList();

            var nodes = new List<MenuNode>();
            for (int s = 0; s < sections.Count; ++s)
            {
                if (sections[s].Title is { } title)
                {
                    nodes.Add(MenuNode.SectionHeader(title)); // 区切り線の位置にカテゴリ名(先頭でも出す)
                }
                else if (s > 0)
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

        private MenuNode BuildNode(MenuItemEntry entry, CommandContext context)
        {
            if (entry.SubMenuId != null)
            {
                return new MenuNode
                {
                    Label = entry.Label ?? entry.Id,
                    Icon = entry.Icon,
                    Children = Build(entry.SubMenuId, context),
                };
            }

            // 動的生成された葉項目はグローバルな commandId を持たず、アクションを直接実行する。
            if (entry.Execute != null)
            {
                return new MenuNode
                {
                    Label = entry.Label ?? entry.Id,
                    Icon = entry.Icon,
                    IsEnabled = true,
                    Command = new InlineMenuCommand(entry.Execute, context),
                    IsChecked = entry.IsChecked?.Invoke(context),
                    ReadIsChecked = ReadChecked(entry, context),
                };
            }

            // 葉項目はコマンドを参照する。コマンド未登録でもラベルは出す（無効表示）。
            CommandDescriptor? cmd = null;
            if (entry.CommandId != null)
            {
                _commands.TryGet(entry.CommandId, out cmd!);
            }

            bool enabled = cmd != null && (cmd.CanExecute?.Invoke(context) ?? true);

            ICommand? command = entry.CommandId != null
                ? new MenuCommand(_commands, entry.CommandId, context, enabled)
                : null;

            return new MenuNode
            {
                Label = entry.Label ?? cmd?.Title ?? entry.Id,
                Icon = entry.Icon ?? cmd?.Icon,
                IsEnabled = enabled,
                Command = command,
                IsChecked = entry.IsChecked?.Invoke(context),
                ReadIsChecked = ReadChecked(entry, context),
                InputGesture = entry.CommandId != null ? _keymap.PrimaryChord(entry.CommandId) : null,
            };
        }

        /// <summary>クリック時に commandId をレジストリ経由で起動する薄いアダプタ。</summary>
        private sealed class MenuCommand : ICommand
        {
            private readonly ICommandRegistry _registry;
            private readonly string _commandId;
            private readonly CommandContext _context;
            private readonly bool _canExecute;

            public MenuCommand(ICommandRegistry registry, string commandId, CommandContext context, bool canExecute)
            {
                _registry = registry;
                _commandId = commandId;
                _context = context;
                _canExecute = canExecute;
            }

            public event EventHandler? CanExecuteChanged { add { } remove { } }

            public bool CanExecute(object? parameter) => _canExecute;

            public void Execute(object? parameter) => _registry.TryInvoke(_commandId, _context);
        }

        /// <summary>動的メニュー項目のクリックを、登録済みコマンドを介さず直接アクションで実行するアダプタ。</summary>
        private static Func<bool>? ReadChecked(MenuItemEntry entry, CommandContext context) =>
            entry.IsChecked is { } isChecked ? () => isChecked(context) : null;

        private sealed class InlineMenuCommand : ICommand
        {
            private readonly Action<CommandContext> _execute;
            private readonly CommandContext _context;

            public InlineMenuCommand(Action<CommandContext> execute, CommandContext context)
            {
                _execute = execute;
                _context = context;
            }

            public event EventHandler? CanExecuteChanged { add { } remove { } }

            public bool CanExecute(object? parameter) => true;

            public void Execute(object? parameter) => _execute(_context);
        }
    }
}
