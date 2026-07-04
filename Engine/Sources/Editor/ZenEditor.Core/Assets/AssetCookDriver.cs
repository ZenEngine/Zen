using System;
using System.Diagnostics;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// クッカー1個を実行する共通ドライバ(in-proc は直接呼び、external はプロセス起動して待つ)。
    /// CLI の cook コマンドと SceneSync の cook-on-resolve(<c>AssetPathResolver</c>)が共用する。
    /// 出力の命名/配置(<see cref="AssetCookContext.OutputPath"/>)は呼び出し側の責務。
    /// </summary>
    public static class AssetCookDriver
    {
        public static AssetCookResult Cook(IAssetCooker cooker, AssetCookContext context) => cooker switch
        {
            IInProcessAssetCooker inProc => inProc.Cook(context),
            IExternalAssetCooker external => RunExternal(external.BuildCommand(context), context.OutputPath),
            _ => AssetCookResult.Fail($"Cooker '{cooker.GetType().Name}' implements neither in-process nor external."),
        };

        // 外部ツールを起動して焼く。成否は exit code + 出力ファイルの存在で判定する。
        private static AssetCookResult RunExternal(ExternalCookCommand cmd, string outputPath)
        {
            var psi = new ProcessStartInfo(cmd.ExecutablePath)
            {
                WorkingDirectory = cmd.WorkingDirectory,
                RedirectStandardError = true,
                UseShellExecute = false,
            };
            foreach (string arg in cmd.Arguments)
            {
                psi.ArgumentList.Add(arg);
            }

            try
            {
                using Process? proc = Process.Start(psi);
                if (proc == null)
                {
                    return AssetCookResult.Fail($"Failed to start tool: {cmd.ExecutablePath}");
                }
                string stderr = proc.StandardError.ReadToEnd();
                bool exited;
                if (cmd.Timeout is { } t)
                {
                    exited = proc.WaitForExit((int)t.TotalMilliseconds);
                }
                else
                {
                    proc.WaitForExit();
                    exited = true;
                }
                if (!exited)
                {
                    try { proc.Kill(entireProcessTree: true); } catch { /* best effort */ }
                    return AssetCookResult.Fail($"Tool timed out: {cmd.ExecutablePath}");
                }
                if (proc.ExitCode != 0)
                {
                    return AssetCookResult.Fail($"Tool exited {proc.ExitCode}: {stderr.Trim()}");
                }
                if (!File.Exists(outputPath))
                {
                    return AssetCookResult.Fail($"Tool did not produce output: {outputPath}");
                }
                return AssetCookResult.Ok();
            }
            catch (Exception ex)
            {
                return AssetCookResult.Fail($"Tool failed: {ex.Message}");
            }
        }
    }
}
