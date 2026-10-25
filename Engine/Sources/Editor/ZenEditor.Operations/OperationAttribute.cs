using System;

namespace ZenEditor.Operations
{
    /// <summary>operation を実行できる場所。</summary>
    public enum OperationTarget
    {
        /// <summary>
        /// 編集セッションが要らない(データ層 DI だけで完結)。エディタ無しなら zen.exe 内で実行する。アセットを書く op は、
        /// 同じプロジェクトのエディタが生きていればエディタへ委譲する(<see cref="OperationDescriptor.EditorOwnsWrites"/>)。
        /// </summary>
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
        /// <summary>メインスレッド = エディタの状態(アセットの実体・Undo の履歴・文書)を持つ 1 本のスレッド(エディタ = UI スレッド、zen.exe = MainThreadInvoker の専用スレッド)。</summary>
        Main,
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
        /// false = アセットの正本(.znasset)を書かない(cook 産物・ログ・画像・プロセスの起動だけ)。<see cref="ReadOnly"/> が false でも
        /// エディタへ委譲しない。既定 true(= 書き込み op はアセットを書くものとして扱う。Operations.md §3.1)。
        /// </summary>
        public bool WritesAssets { get; set; } = true;

        /// <summary>
        /// true = アセットを書くが、呼び出したプロセス(zen.exe)で実行する(Operations.md §3.1)。一括の書き換え・取り込み・
        /// 自分を子プロセスで起動する計測など、エディタのプロセス内で走らせられないもの。エディタが開いているアセットを書き換えても
        /// エディタは読み直さないので、振り分けが注意を診断に足す。
        /// </summary>
        public bool RunsInCallerProcess { get; set; }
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
