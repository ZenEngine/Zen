using System;

namespace ZenEditor.Operations
{
    /// <summary>operation を実行できる場所。</summary>
    public enum OperationTarget
    {
        /// <summary>zen.exe 内(データ層 DI だけで完結)。</summary>
        Headless,
        /// <summary>実行中のエディタプロセス内(JSON-RPC で委譲)。</summary>
        Editor,
        /// <summary>実行中のランタイムプロセス内(エディタ経由で EditorLink に委譲)。</summary>
        Runtime,
    }

    /// <summary>ハンドラを走らせるスレッド。</summary>
    public enum ThreadAffinity
    {
        /// <summary>呼び出しスレッドのまま。</summary>
        Any,
        /// <summary>UI スレッド(エディタ内)。</summary>
        Ui,
        /// <summary>スレッドプール。</summary>
        Worker,
    }

    /// <summary>
    /// operation の宣言。<see cref="IOperationRequest{TResponse}"/> を実装した record に付ける。
    /// 名前は <c>group.name</c>(小文字・<c>.</c> 区切り、group なしも可)で、CLI(<c>zen group name</c>)・
    /// JSON-RPC(method)・MCP(<c>group_name</c>)すべての名前になる。
    /// </summary>
    [AttributeUsage(AttributeTargets.Class, Inherited = false, AllowMultiple = false)]
    public sealed class OperationAttribute : Attribute
    {
        public OperationAttribute(string name) => Name = name;

        public string Name { get; }

        public string? Description { get; set; }

        public OperationTarget Target { get; set; } = OperationTarget.Headless;

        /// <summary>true なら状態を変更しない(MCP の readOnlyHint・UI の確認省略に使う)。</summary>
        public bool ReadOnly { get; set; }

        public ThreadAffinity Affinity { get; set; } = ThreadAffinity.Any;

        /// <summary>打ち切り秒数(0 以下なら無制限)。</summary>
        public double TimeoutSeconds { get; set; } = 30;

        /// <summary>実行に必要な capability(例 "eval")。ホストが有効化していなければ拒否される。</summary>
        public string[] Capabilities { get; set; } = Array.Empty<string>();

        /// <summary>
        /// 書き込みの所有者はエディタ(AgentOperations.md §8.4)。Target=Headless でも、同じプロジェクトでエディタが生きていれば
        /// CLI/MCP はエディタへ委譲する(Undo・dirty・再読込がエディタの経路に乗る)。エディタが無いときだけ headless で直接書く。
        /// </summary>
        public bool EditorOwnsWrites { get; set; }
    }

    /// <summary>CLI の位置引数として束縛するプロパティ。JSON-RPC/MCP ではプロパティ名で受ける。</summary>
    [AttributeUsage(AttributeTargets.Property, Inherited = false, AllowMultiple = false)]
    public sealed class ArgumentAttribute : Attribute
    {
        public ArgumentAttribute(string? name = null) => Name = name;

        /// <summary>ヘルプ表示名。未指定ならプロパティ名。</summary>
        public string? Name { get; }

        public string? Description { get; set; }

        /// <summary>true なら省略可(record の既定値が使われる)。既定は必須。</summary>
        public bool Optional { get; set; }
    }

    /// <summary>CLI の <c>--name</c> オプションとして束縛するプロパティ。JSON-RPC/MCP ではプロパティ名で受ける。</summary>
    [AttributeUsage(AttributeTargets.Property, Inherited = false, AllowMultiple = false)]
    public sealed class OptionAttribute : Attribute
    {
        /// <param name="name">オプション名("out" または "--out")。</param>
        public OptionAttribute(string name) => Name = name;

        public string Name { get; }

        public string? Description { get; set; }

        /// <summary>true なら未指定を引数エラー(終了コード 2)にする。</summary>
        public bool Required { get; set; }
    }
}
