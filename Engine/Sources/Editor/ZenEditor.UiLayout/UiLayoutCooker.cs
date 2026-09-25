using System;
using System.IO;
using System.Runtime.InteropServices;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// UI レイアウトを cook する: **オーサリング JSON → タグ付きバイナリ**(ランタイムはパース無しで読む)。
    ///
    /// 変換自体は <c>Zen-UiLayoutCookHost.dll</c>(C++)へ P/Invoke で委譲する。マークアップの意味論
    /// (ウィジェット型名→生成・フィールド ID・kind・継承順)の真実は C++ の TypeInfo ただ一つなので、
    /// C# 側でタグ付きフォーマットを再実装しない(実装すれば必ず二つ目の真実になり、静かにずれる)。
    /// native が出すのは payload バイト列だけで、.znasset のエンベロープ(AssetId/型 ID)は C# が包む。
    ///
    /// JSON が不正(未登録ウィジェット型・型不一致)なら cook が失敗する = cook がバリデーションを兼ねる。
    /// </summary>
    internal sealed class UiLayoutCooker : AssetCooker<UiLayoutAsset>
    {
        public UiLayoutCooker(IAssetTypeRegistry types) : base(types) { }

        // cook 実装はネイティブ側 → DLL のリンク閉包のソース内容ハッシュが cook キャッシュの無効化キーになる
        // (ウィジェットにプロパティを足すと、全レイアウトが自動で再 cook される)。
        public override string CacheStamp => EngineTools.ToolSourceStamp("Zen-UiLayoutCookHost.dll");

        public override AssetCookResult Cook(UiLayoutAsset asset, AssetCookContext context)
        {
            if (!NativeUiLayoutCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            // native は path 入出力(コマンドレットと同じ C ABI)なので、JSON を一時ファイルへ落として渡す。
            string tempDirectory = Path.Combine(Path.GetTempPath(), "ZenUiLayoutCook", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(tempDirectory);
            string jsonPath = Path.Combine(tempDirectory, "layout.json");
            string binaryPath = Path.Combine(tempDirectory, "layout.bin");
            try
            {
                File.WriteAllText(jsonPath, asset.Markup);

                int code = NativeUiLayoutCook.ZenCookUiLayout(jsonPath, binaryPath);
                if (code != 0)
                {
                    return AssetCookResult.Fail($"ZenCookUiLayout failed ({DescribeCode(code)}).");
                }

                // native cook が吐いたタグ付きバイナリを ZPRB(UiLayoutProduct)で包む(ロード時の version
                // 照合=fail-loud)。IsProduct も明示する(旧: 欠落=source/product の区別が封筒に無かった)。
                var product = new ZenEditor.Generated.Cpp.UiLayoutProductWriter();
                product.Markup.AddRange(File.ReadAllBytes(binaryPath));
                byte[] payload = product.Build();
                var header = new AssetFileHeader
                {
                    AssetId = source.AssetId,
                    AssetTypeId = source.AssetTypeId,
                    SchemaVersion = ZenEditor.Generated.Cpp.UiLayoutProductWriter.ProductVersion,
                    IsProduct = true,
                };

                string? directory = Path.GetDirectoryName(context.OutputPath);
                if (!string.IsNullOrEmpty(directory))
                {
                    Directory.CreateDirectory(directory);
                }
                File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
                return AssetCookResult.Ok();
            }
            catch (IOException ex)
            {
                return AssetCookResult.Fail($"UI layout cook I/O failed: {ex.Message}");
            }
            finally
            {
                try
                {
                    Directory.Delete(tempDirectory, recursive: true);
                }
                catch (IOException)
                {
                    // 一時ファイルの後始末失敗は cook の成否に影響させない。
                }
            }
        }

        private static string DescribeCode(int code) => code switch
        {
            1 => "invalid arguments",
            2 => "could not read the authoring JSON",
            3 => "invalid markup (unknown widget type or property)",
            4 => "could not write the cooked payload",
            _ => $"code {code}",
        };
    }

    /// <summary>Zen-UiLayoutCookHost.dll(C ABI)への P/Invoke と DLL 解決。</summary>
    internal static class NativeUiLayoutCook
    {
        private const string Dll = "Zen-UiLayoutCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core/UiCore/FileSystem)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        // const char* / UTF-8。x64 は単一呼出規約だが慣例で Cdecl を明示。
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookUiLayout(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string inputJsonPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputPayloadPath);

        /// <summary>ウィジェットの作法(UTF-8 JSON)。戻り値 = バイト数(NUL 除く)。容量不足なら書かずに必要量だけ返す。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenDescribeUiWidgets(byte[]? buffer, int capacity);

        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (ToolsDir == null)
            {
                error =
                    $"{Dll} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.";
                return false;
            }
            if (!_searchPathPrepared)
            {
                SetDllDirectory(ToolsDir);
                _searchPathPrepared = true;
            }
            error = null;
            return true;
        }
    }
}
