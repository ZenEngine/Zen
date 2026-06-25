using System;

namespace ZenEditor.CLI
{
    internal static class CliConsole
    {
        /// <summary>stderr へエラーを出し、終了コード 1 を返す。</summary>
        public static int Fail(string message)
        {
            Console.Error.WriteLine("error: " + message);
            return 1;
        }
    }
}
