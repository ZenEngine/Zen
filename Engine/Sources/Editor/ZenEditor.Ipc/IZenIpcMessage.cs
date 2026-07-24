using System;

namespace ZenEditor.Ipc
{
    /// <summary>
    /// 受信 IPC メッセージ(C++ が書き C# が読む ZPRB blob)の契約。実装は **SchemaGen 生成の Reader**
    /// (<c>ZNSTRUCT(Product, CsReader)</c> 宣言から生成。csproj の <c>ZenSchemaGenMessageInterface</c>
    /// にこのインターフェース名を指定すると implements 節が付く)。
    ///
    /// これがあることで <see cref="RuntimeChannel.On{T}"/> が型パラメータだけで
    /// 「typeKey での登録」と「blob の検証付き復号」を両方まかなえる —— 受信側に中央 switch は要らない。
    /// </summary>
    /// <typeparam name="TSelf">実装型そのもの(CRTP。static abstract の解決に使う)。</typeparam>
    public interface IZenIpcMessage<TSelf> where TSelf : IZenIpcMessage<TSelf>
    {
        /// <summary>型識別キー(完全修飾名の FNV-1a = C++ ProductTraits&lt;T&gt;::kTypeKey)。</summary>
        static abstract uint TypeKey { get; }

        /// <summary>blob を検証付きで復号する(version 不一致/破損は false = 呼び出し側が破棄)。</summary>
        static abstract bool TryRead(ReadOnlySpan<byte> blob, out TSelf value);
    }
}
