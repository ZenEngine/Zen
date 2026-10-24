using System;
using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Scripting
{
    /// <summary>
    /// Python から <c>zen</c> として見えるエディタ API のファサード。
    /// UE の <c>unreal</c> / Maya の <c>cmds</c> 相当。pythonnet が .NET オブジェクトを
    /// そのまま Python へマーシャリングするため、ここに生やしたメソッド/プロパティが
    /// Python から直接呼べる(バインディング生成器は不要)。
    ///
    /// メソッド名は Python の慣習に合わせて snake_case で公開する。
    /// </summary>
    public sealed class ZenApi
    {
        private readonly IServiceProvider _services;
        private readonly Action<string> _log;

        public ZenApi(IServiceProvider services, Action<string> log)
        {
            _services = services;
            _log = log;
        }

        /// <summary>エディタの API バージョン。</summary>
        public string version => "0.1";

        /// <summary>エディタのログ/コンソールへ出力する。</summary>
        public void log(string message) => _log(message);

        /// <summary>警告ログ。</summary>
        public void log_warning(string message) => _log("[warn] " + message);

        /// <summary>エラーログ。</summary>
        public void log_error(string message) => _log("[error] " + message);

        /// <summary>
        /// DI からサービスを名前(完全修飾型名)で取得する。
        /// 例: <c>db = zen.get_service("ZenEditor.Core.Assets.IAssetRegistry")</c>。
        /// 返り値は .NET オブジェクトなので、そのまま Python からメソッド呼び出しできる。
        /// 型付きヘルパ(zen.assets 等)は今後ここに足していく。
        /// </summary>
        public object? get_service(string fullTypeName)
        {
            Type? t = ResolveType(fullTypeName);
            if (t == null)
            {
                _log("[error] 型が見つかりません: " + fullTypeName);
                return null;
            }
            return _services.GetService(t);
        }

        private static Type? ResolveType(string fullTypeName)
        {
            Type? t = Type.GetType(fullTypeName);
            if (t != null)
            {
                return t;
            }
            foreach (var asm in AppDomain.CurrentDomain.GetAssemblies())
            {
                t = asm.GetType(fullTypeName);
                if (t != null)
                {
                    return t;
                }
            }
            return null;
        }
    }
}
