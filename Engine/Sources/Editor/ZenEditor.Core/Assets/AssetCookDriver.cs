using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// クッカー1個を実行する共通ドライバ(in-proc は直接呼び、external はプロセス起動して待つ)。
    /// CLI の cook コマンドと SceneSync の cook-on-resolve(<c>AssetPathResolver</c>)が共用する。
    /// 出力の命名/配置(<see cref="AssetCookContext.OutputPath"/>)は呼び出し側の責務。
    ///
    /// **product 封筒の一元処理**: cooker の責務は payload/bulk のみ。エンベロープの参照情報は
    /// cook 成功後にドライバが source から機械転写する(ImportMap[EditorOnly と Include 依存を除去]・RegistryMeta)。
    /// 依存(<see cref="AssetCookResult.Dependencies"/>)も product の ImportMap から導出する —
    /// 「ReferenceViewer が見る依存 = ランタイムが辿る依存」の不変条件をここ 1 箇所で強制する。
    /// **Hard/Soft を問わず全て含める**: この列の役割は「指した先が cook され、パスが解決される」ことの
    /// 保証であって、Hard 閉包の自動ロードとは別。Soft を落とすと、明示ロードした先が出荷ビルドに
    /// 存在せず、エディタの参照索引(AssetIndexService の Links)にも載らない(削除ガードが効かない)。
    /// 再 cook の無効化はこの列ではなく CookManifest(実際に開いたソースのハッシュ)が担うので、
    /// Soft を含めても無駄な再 cook は起きない。
    /// </summary>
    public static class AssetCookDriver
    {
        /// <summary>
        /// 封筒処理の版。変えると全 cooked product が再 cook される(StaticKey に混ぜる)。
        /// </summary>
        public const string EnvelopeVersion = "envelope:3"; // 3 = EditorOnly 参照が ImportMap から落ちる

        /// <param name="log">
        /// 外部ツールの stdout/stderr を1行ずつ受け取る(任意)。エディタの Output Log や CLI コンソールへ流す用途。
        /// in-proc クッカーは出力を持たないので呼ばれない。
        /// </param>
        public static AssetCookResult Cook(IAssetCooker cooker, AssetCookContext context, Action<string>? log = null)
        {
            AssetCookResult result = cooker switch
            {
                IInProcessAssetCooker inProc => CookInProcess(inProc, context),
                IExternalAssetCooker external => RunExternal(external.BuildCommand(context), context.OutputPath, log),
                _ => AssetCookResult.Fail($"Cooker '{cooker.GetType().Name}' implements neither in-process nor external."),
            };
            return result.Success ? PublishEnvelope(context, result, log) : result;
        }

        /// <summary>
        /// in-process cooker の例外は失敗結果に畳む(外部ツール経路と同じ契約)。依存の観測失敗(アクセス拒否等)は
        /// ここで失敗になり、マニフェストも派生キャッシュ記録も書かれない = 嘘の Missing/成功が残らない。
        /// </summary>
        private static AssetCookResult CookInProcess(IInProcessAssetCooker cooker, AssetCookContext context)
        {
            try
            {
                return cooker.Cook(context);
            }
            catch (Exception ex)
            {
                return AssetCookResult.Fail($"Cooker '{cooker.GetType().Name}' threw {ex.GetType().Name}: {ex.Message}");
            }
        }

        /// <summary>
        /// source → product へ封筒(ImportMap/RegistryMeta)を機械転写し、依存を product から導出する。
        /// product が ZNAS でない(封筒を持たない出力)場合はそのまま通す。
        /// </summary>
        private static AssetCookResult PublishEnvelope(
            AssetCookContext context, AssetCookResult result, Action<string>? log)
        {
            try
            {
                if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source)
                    || !AssetFile.TryReadHeader(context.OutputPath, out AssetFileHeader product))
                {
                    return result;
                }

                // ImportMap: source の実行時参照(EditorOnly 除去)を product へ合流。cooker が自分で
                // 書いた行(例: material → 生成時に確定するテクスチャ)が優先で、source 行は不足分だけ足す。
                // cook = 依存グラフの Reference 軸への射影(AssetSystemV2 §4)。Include 依存(内容を
                // 焼き込んだソース)はここで落ちる — 中身はもう product の中にあり、ランタイムが
                // 参照先ファイルをロードする理由が存在しない(例: material instance の親)。
                bool changed = false;
                var seen = new HashSet<AssetId>(product.Imports.Select(import => import.Id));
                foreach (AssetImport import in source.Imports)
                {
                    if (import.Kind == AssetRefKind.EditorOnly || !import.Id.IsValid)
                    {
                        continue; // EditorOnly は shipping の product に出さない(設計 §2)
                    }
                    if (context.ConsumedSourceIds.Contains(import.Id))
                    {
                        continue; // Include 依存(OpenDependencySource で消費)。Reference でもある場合は
                                  // cooker が product へ明示宣言済みのはずで、その行は上の seen が保護する。
                    }
                    if (seen.Add(import.Id))
                    {
                        product.Imports.Add(import);
                        changed = true;
                    }
                }

                // RegistryMeta(名前・MaterialSlots 等の browse/対応表): cooker が書かなければ source を転写。
                if (product.RegistryMeta is not { Length: > 0 } && source.RegistryMeta is { Length: > 0 })
                {
                    product.RegistryMeta = source.RegistryMeta;
                    changed = true;
                }

                if (changed)
                {
                    File.WriteAllBytes(context.OutputPath, AssetFile.RebuildWithHeader(context.OutputPath, product));
                }

                // 依存 = product ImportMap 全体(Hard/Soft 問わず)∪ cooker の手動宣言(移行期の互換。将来は廃止)。
                AssetId[] dependencies = product.Imports
                    .Where(import => import.Id.IsValid)
                    .Select(import => import.Id)
                    .Union(result.Dependencies)
                    .Distinct()
                    .ToArray();
                return new AssetCookResult { Warnings = result.Warnings, Dependencies = dependencies };
            }
            catch (Exception ex)
            {
                // 封筒転写の失敗で cook 自体は殺さない(旧挙動と同じ product は出ている)。ただし黙らせない。
                log?.Invoke($"[cook] product envelope publish failed for {context.OutputPath}: {ex.Message}");
                return result;
            }
        }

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
