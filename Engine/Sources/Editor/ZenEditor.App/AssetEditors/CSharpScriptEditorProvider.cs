using System;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.App.Scripting;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// C# スクリプト(.cs)のエディタ = 外部 IDE。他のアセットと同じ振り分け(<see cref="IAssetEditorService"/>)
    /// に拡張子キーで参加する(コンテンツブラウザ側の特別扱いを持たない)。
    /// 単体ファイルのシェル起動は VS だと Miscellaneous Files(IntelliSense/ビルド不可)になるため、
    /// csproj+sln を(無ければ)用意し、<b>ソリューションコンテキスト付き</b>で開く。
    /// </summary>
    internal sealed class CSharpScriptEditorProvider : IAssetEditorProvider
    {
        private readonly IContentMount _mount;
        private readonly IToastService _toasts;

        public CSharpScriptEditorProvider(IContentMount mount, IToastService toasts)
        {
            _mount = mount;
            _toasts = toasts;
        }

        public Type? AssetType => null; // .cs は .znasset ヘッダ型を持たない → 拡張子で振り分け

        public string? Extension => ".cs";

        public Task OpenAsync(AssetEditorRequest request)
        {
            if (!_mount.TryResolve(request.VirtualPath, out string realPath) || !File.Exists(realPath))
            {
                _toasts.Show(new Toast
                {
                    Message = $"スクリプトの実体が見つかりません: {request.VirtualPath}",
                    Severity = ToastSeverity.Error,
                });
                return Task.CompletedTask;
            }

            // Scripts/ 配下なら Game csproj の一員としてソリューションで開く(VS: 実行中インスタンス再利用
            // → devenv 起動)。Scripts/ 外の .cs や VS 不在時は従来どおり OS 既定アプリへ。
            if (ScriptWorkspace.Contains(realPath))
            {
                string? workspace = ScriptWorkspace.EnsureWorkspace();
                if (workspace != null && VisualStudioLauncher.OpenInSolution(workspace, realPath))
                {
                    return Task.CompletedTask;
                }
            }
            Process.Start(new ProcessStartInfo(realPath) { UseShellExecute = true });
            return Task.CompletedTask;
        }
    }
}
