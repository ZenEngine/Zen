using System;
using System.Runtime.InteropServices;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// StaticMesh の cook を MeshCook(C++)へ委譲するインプロセスクッカー。<c>Zen-MeshCookHost.dll</c> を
    /// P/Invoke し、入力 .znasset(Fbx2Asset 出力)→ cook 済みランタイム .znasset(<see cref="AssetCookContext.OutputPath"/>)
    /// へ変換する。重い最適化(頂点キャッシュ/量子化/LOD/メッシュレット)はネイティブ側に集約する。
    /// payload/bulk は native が読み書きするため、C# 側で .znasset をデシリアライズしない。
    /// </summary>
    internal sealed class StaticMeshCooker : IInProcessAssetCooker
    {
        public Type AssetType => typeof(StaticMeshAsset);

        // cook 実装はネイティブ側なので、DLL の内容ハッシュがそのまま cook キャッシュの無効化キーになる
        // (MeshCook を再ビルドすると全メッシュが自動再 cook される)。
        public string CacheStamp => EngineTools.ToolStamp("Zen-MeshCookHost.dll");

        public object? CreateDefaultOptions() => null;

        public AssetCookResult Cook(AssetCookContext context)
        {
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }

            int code = NativeMeshCook.ZenCookStaticMesh(context.AssetFilePath, context.OutputPath);
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail(
                    $"ZenCookStaticMesh('{context.AssetFilePath}') failed (code {code}).");
        }
    }

    /// <summary>Zen-MeshCookHost.dll(C ABI)への P/Invoke と DLL 解決。</summary>
    internal static class NativeMeshCook
    {
        private const string Dll = "Zen-MeshCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core/Asset/FileSystem)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        // const char* / UTF-8。x64 は単一呼出規約だが慣例で Cdecl を明示。
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookStaticMesh(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output);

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
                // 依存 Zen-*.dll は DLL と同ディレクトリ。OS の DLL 検索パスへ追加する。
                SetDllDirectory(ToolsDir);
                _searchPathPrepared = true;
            }
            error = null;
            return true;
        }
    }
}
