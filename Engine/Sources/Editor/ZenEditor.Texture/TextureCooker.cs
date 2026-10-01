using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using ZenEditor.Image;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// Texture2D の cook を <c>Zen-TextureCookHost.dll</c>(C++ texcook: mip 生成 + BC1/3/5/7/6H 圧縮 + product 書き出し)へ
    /// P/Invoke で委譲するインプロセスクッカー。旧 Zen-TextureCooker.exe 起動方式の置き換え
    /// (プロセス起動が消え、複数テクスチャを呼び出し側で並列に焼ける)。並列の主軸は cook 単位(外側)で、
    /// DLL 内のブロック行並列は同時ジョブ数で割った残りのコアだけ使う(<see cref="NativeTextureCook.EncoderThreadsFor"/>)。
    ///
    /// 契約(AssetSystemV2: source は C# 閉域): native にアセット payload を読ませない。
    /// Compression/AddressMode/MipGen/sRGB/ソース形式/W/H は<b>ここで</b>アセットから読み、値として渡す
    /// (<see cref="TextureCookRequest.From"/>)。ピクセルは C# が bulk を読んでメモリで渡す。
    /// guid は入力ヘッダから引き継ぎ、ランタイムは cooked のヘッダ guid で参照解決する。
    /// 封筒(ImportMap/RegistryMeta の引き継ぎ)は AssetCookDriver が一元処理する — ここでは書かない。
    /// </summary>
    internal sealed class TextureCooker : AssetCooker<Texture2DAsset>
    {
        public TextureCooker(IAssetTypeRegistry types) : base(types) { }

        // cook 実装はネイティブ側なので、DLL のリンク閉包のソース内容ハッシュが cook キャッシュの無効化キーになる
        // (texcook のソースを変えると全テクスチャが自動再 cook。単なる Rebuild では再 cook されない)。
        public override string CacheStamp => EngineTools.ToolSourceStamp(NativeTextureCook.Dll);

        public override AssetCookResult Cook(Texture2DAsset asset, AssetCookContext context)
        {
            if (!NativeTextureCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            if (asset.SourceData is not { Width: > 0, Height: > 0, Pixels: { } bulk })
            {
                return AssetCookResult.Fail($"Texture '{context.AssetFilePath}' has no source pixels (SourceData/Pixels).");
            }
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader header))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            TextureCookRequest request = TextureCookRequest.From(asset);
            byte[] pixels = bulk.Load();
            long expected = (long)request.Width * request.Height * TextureSourceFormatInfo.BytesPerPixel(request.SourceFormat);
            if (pixels.LongLength < expected)
            {
                return AssetCookResult.Fail(
                    $"Texture '{context.AssetFilePath}' pixel bulk too small ({pixels.LongLength} < {expected}).");
            }

            var log = new List<string>();
            int code = NativeTextureCook.CookTexture2D(request, header.AssetId, pixels, context.OutputPath, log);
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail(
                    $"ZenCookTexture2D('{context.AssetFilePath}') failed ({NativeTextureCook.Describe(code)}): {string.Join(" | ", log)}");
        }
    }

    /// <summary>
    /// アセットのオーサリング値 → cook 入力値の導出(純関数)。旧 BuildCommand が CLI 引数へ焼いていた
    /// 意味づけ(sRGB は BaseColor のみ・MipGen の既定は average・Sharpen 未実装=average)をここ 1 箇所に置き、
    /// テストはこの record を検証する。native(DLL)は値をそのまま受け取るだけで意味づけを知らない。
    /// </summary>
    internal sealed record TextureCookRequest(
        int Width,
        int Height,
        TextureSourceFormat SourceFormat,
        TextureCompression Compression,
        TextureAddress AddressMode,
        bool Srgb,
        TextureCookMipGen MipGen,
        float AlphaCoverageThreshold,
        float CompressionQuality,
        int MaxTextureSize,
        bool FlipGreenChannel)
    {
        public static TextureCookRequest From(Texture2DAsset texture)
        {
            TextureCompression compression = texture.Compression;
            // mip 生成方式(TextureAsset.MipGen)。NoMipmaps = mip0 のみ。Sharpen は未実装(average と同じ)。
            // FromTextureGroup = グループ既定 = average。
            TextureCookMipGen mipGen = texture.MipGen switch
            {
                MipGenSettings.NoMipmaps => TextureCookMipGen.None,
                MipGenSettings.PreserveAlphaCoverage => TextureCookMipGen.Coverage,
                _ => TextureCookMipGen.Average,
            };
            return new TextureCookRequest(
                texture.SourceData?.Width ?? 0,
                texture.SourceData?.Height ?? 0,
                texture.SourceData?.Format ?? TextureSourceFormat.RGBA8,
                compression,
                texture.AddressMode,
                // sRGB は Compression から導出する(BaseColor のみ sRGB)。導出は C# 側で完結させる。
                Srgb: compression == TextureCompression.BaseColor,
                mipGen,
                (float)Math.Clamp(texture.AlphaCoverageThreshold, 0.0, 1.0),
                // BC7 の符号化強度(0 = 最速 .. 1 = 既定の品質)。意味づけ(プリセットへの割り当て)は native 側。
                (float)Math.Clamp(texture.CompressionQuality, 0.0, 1.0),
                // 0 = 無制限。それ以外は長辺がこの値以下になるまで縮めてから焼く。
                Math.Max(0, texture.MaxTextureSize),
                texture.FlipGreenChannel);
        }
    }

    /// <summary>mip 生成方式(native ZenTextureMipGen と同番号)。</summary>
    internal enum TextureCookMipGen
    {
        None = 0,
        Average = 1,
        Coverage = 2,
    }

    /// <summary>Zen-TextureCookHost.dll(C ABI)への P/Invoke と DLL 解決。</summary>
    internal static class NativeTextureCook
    {
        public const string Dll = "Zen-TextureCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core 等)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        // 同時に走っている cook 数。エンコーダ内スレッド数 = 論理コア数 / 同時ジョブ数。
        // 外側(cook 単位)の並列が主で、内側(ブロック行)は「1 枚しか焼いていないとき」だけ全コアを使う
        // = 閉包 cook で 24 ジョブ同時なら各 1 スレッド、エディタで 1 枚だけなら全コア。
        // 両方を同時に全開にするオーバーサブスクリプション(ジョブ数×コア数のスレッド)を避ける。
        private static int _activeJobs;

        /// <summary>今この瞬間に走っている in-proc テクスチャ cook 数(テスト/診断用)。</summary>
        public static int ActiveJobs => Volatile.Read(ref _activeJobs);

        internal static uint EncoderThreadsFor(int activeJobs, int processorCount)
            => (uint)Math.Max(1, processorCount / Math.Max(1, activeJobs));

        /// <summary>native の ZenTexture2DCookDesc と同一レイアウト(size で前方互換)。</summary>
        [StructLayout(LayoutKind.Sequential)]
        private struct ZenTexture2DCookDesc
        {
            public uint Size;
            public uint Width;
            public uint Height;
            public uint SourceFormat;   // ZenTextureSourceFormat
            public uint Compression;    // ZenTextureCompression
            public uint MipGen;         // ZenTextureMipGen
            public uint AddressMode;    // 0 wrap / 1 clamp / 2 mirror
            public uint Srgb;
            public uint ForceRgba8;
            public float AlphaCoverageThreshold;
            public uint ThreadCount;    // 0 = 自動
            // uint8_t assetGuid[16](オフセット 44・4B 整列)。zen::Guid{low,high} の memcpy 契約(= AssetId Low@0 / High@8)。
            // ulong で宣言すると 8B 整列で 48 へずれて native と食い違うため、uint×4 で同じ並びを作る。
            public uint Guid0;
            public uint Guid1;
            public uint Guid2;
            public uint Guid3;
            public float CompressionQuality; // 0 = 最速 .. 1 = 既定の品質(BC7)
            public uint MaxSize;             // 0 = 無制限
            public uint FlipGreenChannel;    // 1 = G を反転してから焼く
        }

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void ZenTexLogFn(IntPtr user, int level, IntPtr utf8Line);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int ZenCookTexture2D(
            ref ZenTexture2DCookDesc desc, byte[] pixels, ulong pixelBytes,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputPath,
            ZenTexLogFn? log, IntPtr logUser);

        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (ToolsDir == null)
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
        /// 2D テクスチャを cook する(スレッドセーフ・再入可能。別テクスチャなら複数スレッドから同時に呼べる)。
        /// 戻り値 = native の終了コード(0 成功)。native のログ行(info 含む)は <paramref name="log"/> へ溜める。
        /// </summary>
        public static int CookTexture2D(
            TextureCookRequest request, ZenEditor.Primitives.AssetId assetId, byte[] pixels, string outputPath, List<string> log)
        {
            int active = Interlocked.Increment(ref _activeJobs);
            try
            {
            var desc = new ZenTexture2DCookDesc
            {
                Size = (uint)Marshal.SizeOf<ZenTexture2DCookDesc>(),
                Width = (uint)request.Width,
                Height = (uint)request.Height,
                SourceFormat = ToNativeSourceFormat(request.SourceFormat),
                Compression = (uint)request.Compression,
                MipGen = (uint)request.MipGen,
                AddressMode = (uint)request.AddressMode,
                Srgb = request.Srgb ? 1u : 0u,
                ForceRgba8 = 0,
                AlphaCoverageThreshold = request.AlphaCoverageThreshold,
                ThreadCount = EncoderThreadsFor(active, Environment.ProcessorCount),
                Guid0 = (uint)assetId.Low,
                Guid1 = (uint)(assetId.Low >> 32),
                Guid2 = (uint)assetId.High,
                Guid3 = (uint)(assetId.High >> 32),
                CompressionQuality = request.CompressionQuality,
                MaxSize = (uint)request.MaxTextureSize,
                FlipGreenChannel = request.FlipGreenChannel ? 1u : 0u,
            };
            // デリゲートは呼び出し中だけ生きていればよい(native は保持しない)。
            ZenTexLogFn sink = (_, _, line) =>
            {
                string? text = Marshal.PtrToStringUTF8(line);
                if (text != null)
                {
                    lock (log) { log.Add(text); }
                }
            };
            int code = ZenCookTexture2D(ref desc, pixels, (ulong)pixels.LongLength, outputPath, sink, IntPtr.Zero);
            GC.KeepAlive(sink);
            return code;
            }
            finally
            {
                Interlocked.Decrement(ref _activeJobs);
            }
        }

        // C# TextureSourceFormat(wire 値 1..6)→ native ZenTextureSourceFormat(0..5)。番号が違うので名前で写す。
        private static uint ToNativeSourceFormat(TextureSourceFormat format) => format switch
        {
            TextureSourceFormat.G8 => 1u,
            TextureSourceFormat.G16 => 2u,
            TextureSourceFormat.RGBA16 => 3u,
            TextureSourceFormat.RGBA16F => 4u,
            TextureSourceFormat.RGBA32F => 5u,
            _ => 0u,
        };

        public static string Describe(int code) => code switch
        {
            1 => "code 1: 引数不正",
            4 => "code 4: ピクセル不足または mip 生成失敗",
            5 => "code 5: 書込失敗",
            6 => "code 6: 幅/高さ不明",
            _ => $"code {code}",
        };
    }
}
