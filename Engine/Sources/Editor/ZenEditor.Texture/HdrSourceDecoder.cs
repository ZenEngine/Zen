using System;
using System.Diagnostics;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .hdr / .exr を RGBA32F のソースピクセルへ展開する。デコードは native ツール
    /// (Zen-TextureCooker --decode-image)へ委譲する — OpenEXR のデコーダをマネージドで二重に持たない
    /// (cook 側が既に同じデコーダを使っている。実装が 2 つあると挙動がずれる)。
    /// </summary>
    internal static class HdrSourceDecoder
    {
        private const string ToolName = "Zen-TextureCooker.exe";

        /// <summary>'ZIMG'(リトルエンディアンの uint32)。--decode-image の出力ヘッダ先頭。</summary>
        private const uint Magic = 0x474D495Au;

        private const int HeaderSize = 16; // magic + width + height + format

        /// <summary>
        /// 展開する。失敗時は <paramref name="error"/> にそのまま表示できる理由を入れて false。
        /// 出力は密パックの RGBA32F(左上原点・行優先)。
        /// </summary>
        public static bool TryDecode(string sourcePath, out int width, out int height,
            out byte[] pixels, out string error)
        {
            width = 0;
            height = 0;
            pixels = Array.Empty<byte>();

            string? exe = EngineTools.ResolveTool(ToolName);
            if (exe == null)
            {
                error = $"{ToolName} not found. HDR/EXR import needs the native decoder. " +
                    "Build engine tools or set ZEN_ENGINE_TOOLS_DIR.";
                return false;
            }

            string temp = Path.Combine(Path.GetTempPath(), $"ZenHdrImport_{Guid.NewGuid():N}.bin");
            try
            {
                var psi = new ProcessStartInfo(exe)
                {
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    RedirectStandardError = true,
                    RedirectStandardOutput = true,
                };
                psi.ArgumentList.Add("--decode-image");
                psi.ArgumentList.Add("--in");
                psi.ArgumentList.Add(sourcePath);
                psi.ArgumentList.Add("--out");
                psi.ArgumentList.Add(temp);

                using (Process? process = Process.Start(psi))
                {
                    if (process == null)
                    {
                        error = $"Failed to start {ToolName}.";
                        return false;
                    }
                    string toolError = process.StandardError.ReadToEnd();
                    process.StandardOutput.ReadToEnd();
                    if (!process.WaitForExit(120_000))
                    {
                        try { process.Kill(entireProcessTree: true); } catch { /* best effort */ }
                        error = $"{ToolName} timed out decoding '{sourcePath}'.";
                        return false;
                    }
                    if (process.ExitCode != 0)
                    {
                        error = $"Failed to decode '{sourcePath}': {toolError.Trim()}";
                        return false;
                    }
                }

                byte[] raw = File.ReadAllBytes(temp);
                if (raw.Length < HeaderSize || BitConverter.ToUInt32(raw, 0) != Magic)
                {
                    error = $"Unexpected decoder output for '{sourcePath}'.";
                    return false;
                }
                width = (int)BitConverter.ToUInt32(raw, 4);
                height = (int)BitConverter.ToUInt32(raw, 8);
                long expected = (long)width * height * 16;
                if (width <= 0 || height <= 0 || raw.Length - HeaderSize < expected)
                {
                    error = $"Truncated decoder output for '{sourcePath}'.";
                    width = 0;
                    height = 0;
                    return false;
                }
                pixels = new byte[expected];
                Array.Copy(raw, HeaderSize, pixels, 0, expected);
                error = string.Empty;
                return true;
            }
            catch (IOException ex)
            {
                error = $"Failed to decode '{sourcePath}': {ex.Message}";
                return false;
            }
            finally
            {
                try { File.Delete(temp); } catch { /* best effort */ }
            }
        }
    }
}
