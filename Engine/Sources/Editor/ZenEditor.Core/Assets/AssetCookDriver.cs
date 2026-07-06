using System;
using System.Diagnostics;
using System.IO;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// クッカー1個を実行する共通ドライバ(in-proc は直接呼び、external はプロセス起動して待つ)。
    /// CLI の cook コマンドと SceneSync の cook-on-resolve(<c>AssetPathResolver</c>)が共用する。
    /// 出力の命名/配置(<see cref="AssetCookContext.OutputPath"/>)は呼び出し側の責務。
    /// </summary>
    public static class AssetCookDriver
    {
        /// <param name="log">
        /// 外部ツールの stdout/stderr を1行ずつ受け取る(任意)。エディタの Output Log や CLI コンソールへ流す用途。
        /// in-proc クッカーは出力を持たないので呼ばれない。
        /// </param>
        public static AssetCookResult Cook(IAssetCooker cooker, AssetCookContext context, Action<string>? log = null) => cooker switch
        {
            IInProcessAssetCooker inProc => inProc.Cook(context),
            IExternalAssetCooker external => RunExternal(external.BuildCommand(context), context.OutputPath, log),
            _ => AssetCookResult.Fail($"Cooker '{cooker.GetType().Name}' implements neither in-process nor external."),
        };

        // 外部ツールを起動して焼く。成否は exit code + 出力ファイルの存在で判定する。
        // 黒いコンソール窓を出さない(CreateNoWindow)。stdout/stderr は exit 前から非同期で排出し
        // (パイプ枯渇デッドロック防止)、各行を log へ流す。
        private static AssetCookResult RunExternal(ExternalCookCommand cmd, string outputPath, Action<string>? log)
        {
            var psi = new ProcessStartInfo(cmd.ExecutablePath)
            {
                WorkingDirectory = cmd.WorkingDirectory,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true, // コンソールサブシステムのツールの黒窓を出さない
            };
            foreach (string arg in cmd.Arguments)
            {
                psi.ArgumentList.Add(arg);
            }

            try
            {
                using var proc = new Process { StartInfo = psi };

                var stderr = new StringBuilder();
                proc.OutputDataReceived += (_, e) => { if (e.Data != null) { log?.Invoke(e.Data); } };
                proc.ErrorDataReceived += (_, e) =>
                {
                    if (e.Data != null)
                    {
                        stderr.AppendLine(e.Data);
                        log?.Invoke(e.Data);
                    }
                };

                proc.Start();
                proc.BeginOutputReadLine();
                proc.BeginErrorReadLine();

                if (cmd.Timeout is { } t)
                {
                    if (!proc.WaitForExit((int)t.TotalMilliseconds))
                    {
                        try { proc.Kill(entireProcessTree: true); } catch { /* best effort */ }
                        return AssetCookResult.Fail($"Tool timed out: {cmd.ExecutablePath}");
                    }
                }
                else
                {
                    proc.WaitForExit();
                }
                proc.WaitForExit(); // 非同期リーダのフラッシュ完了を待つ(タイムアウト版だけだと取りこぼす)

                if (proc.ExitCode != 0)
                {
                    return AssetCookResult.Fail($"Tool exited {proc.ExitCode}: {stderr.ToString().Trim()}");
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
