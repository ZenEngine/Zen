using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// FBX を StaticMesh(.znasset)へインポートする外部インポータ。FBX 読み込み(ufbx)依存は native の
    /// <c>Zen-Fbx2AssetHost.dll</c> に隔離されているため、ここでは DLL を P/Invoke でインプロセス呼び出しして
    /// geometry artifact + scene.json を生成させ、ドライバ(<see cref="AssetImportService"/>)が生成物を対象フォルダへ
    /// 採用する(payload/bulk は native フォーマット。C# で再シリアライズしない)。
    /// 旧来の exe 起動(<c>Zen-Fbx2Asset.exe</c>)は DLL が見つからない場合のフォールバックとして残す。
    /// native 側は再入可能なので、複数ファイルの並列インポートはドライバ/呼び出し側が自由に行える。
    /// </summary>
    public sealed class FbxMeshImporter : IExternalAssetImporter
    {
        private const string ToolExe = "Zen-Fbx2Asset.exe";

        public int Priority => 0;

        public bool CanImport(string fileExtension) =>
            string.Equals(fileExtension, ".fbx", StringComparison.OrdinalIgnoreCase);

        public object? CreateDefaultOptions() => new FbxImportOptions();

        public ExternalImportCommand BuildCommand(AssetImportContext context)
        {
            // 設定 → native オプション。native が解釈する項目だけ渡す(マテリアル/テクスチャ/サブフォルダは C# 側の合成で扱う)。
            var options = context.Options as FbxImportOptions;

            // 出力は temp の一意ディレクトリ。native は **メッシュノードごとに geometry artifact を生成**し
            // (Unity/UE の Combine off と同じ)、ドライバがディレクトリ内の生成物をすべて対象フォルダへ採用する。
            string outputDir = Path.Combine(
                Path.GetTempPath(), "ZenFbxImport",
                Path.GetFileNameWithoutExtension(context.SourcePath) + "_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(outputDir);

            double metersPerUnit = options is { MetersPerUnit: > 0.0 } ? options.MetersPerUnit : 0.0;
            // 軸系は native が FBX の宣言から自動変換する。Auto 以外は「宣言が嘘」の申告なので上書きを渡す。
            char upAxis = options?.SourceUpAxis switch
            {
                FbxSourceUpAxis.Y => 'y',
                FbxSourceUpAxis.Z => 'z',
                _ => '\0',
            };

            // DLL があればインプロセス(既定)。無ければ exe 起動にフォールバック(引数は従来どおり)。
            if (NativeFbxImport.IsAvailable(out _))
            {
                string source = context.SourcePath;
                return new ExternalImportCommand(
                    NativeFbxImport.DllPath!,
                    Array.Empty<string>(),
                    NativeFbxImport.ToolsDir!,
                    outputDir,
                    TimeSpan.FromMinutes(5),
                    InProcessRun: () => NativeFbxImport.Import(source, outputDir, metersPerUnit, upAxis));
            }

            // 見つからなければ名前のみ渡す(ドライバが存在チェックで失敗報告する)。
            string exe = EngineTools.ResolveTool(ToolExe) ?? ToolExe;
            var args = new System.Collections.Generic.List<string>(4) { context.SourcePath, outputDir };
            if (metersPerUnit > 0.0)
            {
                args.Add("--unit-scale=" + metersPerUnit.ToString("R", System.Globalization.CultureInfo.InvariantCulture));
            }
            if (upAxis != '\0')
            {
                args.Add("--up-axis=" + upAxis);
            }
            string workingDir = Path.GetDirectoryName(exe) ?? ".";
            return new ExternalImportCommand(exe, args, workingDir, outputDir, TimeSpan.FromMinutes(5));
        }
    }

    /// <summary>Zen-Fbx2AssetHost.dll(C ABI)への P/Invoke と DLL 解決(NativeMeshCook と同じ作法)。</summary>
    internal static class NativeFbxImport
    {
        private const string Dll = "Zen-Fbx2AssetHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core/Mesh/MeshCook)が同居する。
        public static string? DllPath { get; } = EngineTools.ResolveTool(Dll);
        public static string? ToolsDir => DllPath != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        /// <summary>native の ZenFbxImportOptions と同一レイアウト(size で前方互換)。</summary>
        [StructLayout(LayoutKind.Sequential)]
        private struct ZenFbxImportOptions
        {
            public uint Size;
            public double MetersPerUnitOverride; // 0 = 自動
            public byte UpAxisOverride;          // 0 / 'y' / 'z'
        }

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void ZenFbxLogFn(IntPtr user, int level, IntPtr utf8Line);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int ZenImportFbx(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output,
            ref ZenFbxImportOptions options,
            ZenFbxLogFn? log, IntPtr logUser);

        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (DllPath == null)
            {
                error = $"{Dll} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, or place it under <engine>/binaries/tools.";
                return false;
            }
            if (!_searchPathPrepared)
            {
                // 依存 Zen-*.dll は DLL と同ディレクトリ。OS の DLL 検索パスへ追加する(FreeLibrary はしない)。
                SetDllDirectory(ToolsDir);
                _searchPathPrepared = true;
            }
            error = null;
            return true;
        }

        /// <summary>
        /// FBX を outputDir へ変換する(スレッドセーフ・再入可能)。失敗時は native のログ(warn/error 行)を理由に載せる。
        /// </summary>
        public static AssetImportResult Import(string sourcePath, string outputDir, double metersPerUnit, char upAxis)
        {
            if (!IsAvailable(out string? error))
            {
                return AssetImportResult.Fail(error!);
            }
            var options = new ZenFbxImportOptions
            {
                Size = (uint)Marshal.SizeOf<ZenFbxImportOptions>(),
                MetersPerUnitOverride = metersPerUnit,
                UpAxisOverride = (byte)upAxis,
            };
            // ログは warn/error 行だけ保持する(info は exe 時代の stdout と同じく捨てる)。
            var diagnostics = new StringBuilder();
            ZenFbxLogFn log = (_, level, line) =>
            {
                if (level >= 1)
                {
                    diagnostics.AppendLine(Marshal.PtrToStringUTF8(line));
                }
            };
            int code;
            try
            {
                code = ZenImportFbx(sourcePath, outputDir, ref options, log, IntPtr.Zero);
            }
            catch (Exception ex)
            {
                return AssetImportResult.Fail($"Importer call failed: {ex.Message}");
            }
            finally
            {
                GC.KeepAlive(log); // native 呼び出し中はデリゲートを回収させない
            }
            if (code != 0)
            {
                string text = diagnostics.ToString().Trim();
                return AssetImportResult.Fail(
                    string.IsNullOrEmpty(text) ? $"Importer failed with exit code {code}: {Dll}" : text);
            }
            return AssetImportResult.Ok(Array.Empty<Asset>());
        }
    }
}
