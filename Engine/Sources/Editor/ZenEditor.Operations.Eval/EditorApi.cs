using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.Operations.Eval
{
    /// <summary>
    /// スクリプトの globals(<c>Api</c>)。IServiceProvider は渡さず、観察と外部実行可能コマンドに限定する。
    /// これは **sandbox ではない**(C# 標準 API に到達できる)。守るのは「うっかり」であって「悪意」ではない。
    /// </summary>
    public sealed class EditorApi
    {
        private readonly StringBuilder _output = new();
        private readonly ISelectionService _selection;

        public EditorApi(ILogService log, IAssetRegistry assets, ISceneService scenes, ISelectionService selection, ICommandRegistry commands,
            IServiceProvider? services = null)
        {
            Log = log;
            Assets = assets;
            Scenes = scenes;
            _selection = selection;
            Commands = commands;
            Services = services;
        }

        /// <summary>globals のメンバーは直接参照できるが、明示的に <c>Api.X</c> と書けるよう自己参照も出す。</summary>
        public EditorApi Api => this;

        public ILogService Log { get; }
        public IAssetRegistry Assets { get; }
        public ISceneService Scenes { get; }
        public ICommandRegistry Commands { get; }
        /// <summary>
        /// エディタの DI コンテナ(null = テスト等で無い)。スクリプトから登録済みサービス(例: ViewportService)を
        /// <c>Api.Services.GetService(typeof(T))</c> で引く。View / private をリフレクションで掘らずに済む正規の入口。
        /// </summary>
        public IServiceProvider? Services { get; }

        /// <summary>現在の選択(読み取り)。</summary>
        public IReadOnlyList<object> Selection => _selection.Selection;

        /// <summary>スクリプトからの出力(<c>Print</c>)。応答の <c>output</c> に載る。</summary>
        public string Output => _output.ToString();

        public void Print(object? value) => _output.AppendLine(value?.ToString());

        /// <summary>外部実行可能なコマンドを実行する(<c>command.invoke</c> と同じ制約)。</summary>
        public bool Invoke(string commandId)
        {
            if (!Commands.TryGet(commandId, out CommandDescriptor command) || !command.ExternallyInvocable)
            {
                return false;
            }
            var ctx = new CommandContext { Source = "eval", Selection = _selection.Selection };
            if (!(command.CanExecute?.Invoke(ctx) ?? true))
            {
                return false;
            }
            command.Execute(ctx);
            return true;
        }

        /// <summary>アクティブシーンのエンティティ(フラット)。</summary>
        public IEnumerable<Entity> Entities()
        {
            EntityDocument? document = Scenes.ActiveDocument;
            if (document == null)
            {
                yield break;
            }
            var stack = new Stack<Entity>(document.Asset.Entities.AsEnumerable().Reverse());
            while (stack.Count > 0)
            {
                Entity e = stack.Pop();
                yield return e;
                for (int i = e.Children.Count - 1; i >= 0; i--)
                {
                    stack.Push(e.Children[i]);
                }
            }
        }

        internal void ClearOutput() => _output.Clear();
    }
}
