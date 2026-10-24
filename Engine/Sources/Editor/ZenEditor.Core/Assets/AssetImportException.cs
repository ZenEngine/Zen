using System;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 取り込みの失敗(ソースが無い・インポータが無い・外部ツールの失敗・ツールの出力が読めない)。
    /// メッセージに理由とどのファイルかを入れる。失敗を null で返して呼び出し側が理由を失うのを避けるため。
    /// </summary>
    public sealed class AssetImportException : Exception
    {
        public AssetImportException(string message) : base(message)
        {
        }
    }
}
