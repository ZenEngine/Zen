using System;
using System.Collections.Generic;

namespace ZenEditor.Extensibility
{
    /// <summary>
    /// 1 つのコマンドの宣言。<see cref="Id"/> が安定した同一性（= VS Code の command id / Flutter の Intent）。
    /// gesture はここには持たない。バインドは <see cref="IKeymap"/> に分離する。
    /// 文脈で動作を分けたい場合は別 id を立て、keymap 側の <c>When</c> で同キーに割り当てる。
    /// </summary>
    public sealed class CommandDescriptor
    {
        public required string Id { get; init; }
        public required string Title { get; init; }

        /// <summary>コマンドパレットでの分類（"File" / "Viewport" 等）。</summary>
        public string Category { get; init; } = string.Empty;

        /// <summary>任意アイコン（グリフ文字 or パスデータ）。メニューが上書きしなければこれを使う。</summary>
        public string? Icon { get; init; }

        public required Action<CommandContext> Execute { get; init; }
        public Func<CommandContext, bool>? CanExecute { get; init; }
    }

    /// <summary>
    /// 全コマンドの平坦・グローバルなレジストリ。メニュー / ショートカット / コマンドパレットの単一の真実。
    /// </summary>
    public interface ICommandRegistry
    {
        void Register(CommandDescriptor command);
        bool TryGet(string id, out CommandDescriptor command);
        bool CanExecute(string id, CommandContext context);

        /// <summary>id を解決して実行する。未登録 / CanExecute=false なら false。</summary>
        bool TryInvoke(string id, CommandContext context);

        IReadOnlyCollection<CommandDescriptor> All { get; }
        event Action? Changed;
    }

    public sealed class CommandRegistry : ICommandRegistry
    {
        private readonly Dictionary<string, CommandDescriptor> _commands = new();

        public event Action? Changed;

        public void Register(CommandDescriptor command)
        {
            // 後勝ち。本体機能の既定をプラグインが上書きできる（dogfooding 方針）。
            _commands[command.Id] = command;
            Changed?.Invoke();
        }

        public bool TryGet(string id, out CommandDescriptor command) =>
            _commands.TryGetValue(id, out command!);

        public bool CanExecute(string id, CommandContext context) =>
            _commands.TryGetValue(id, out CommandDescriptor? cmd) && (cmd.CanExecute?.Invoke(context) ?? true);

        public bool TryInvoke(string id, CommandContext context)
        {
            if (!_commands.TryGetValue(id, out CommandDescriptor? cmd))
            {
                return false;
            }
            if (cmd.CanExecute != null && !cmd.CanExecute(context))
            {
                return false;
            }
            cmd.Execute(context);
            return true;
        }

        public IReadOnlyCollection<CommandDescriptor> All => _commands.Values;
    }
}
