using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// マテリアル(.material)をランタイム消費形式へ cook する。
    ///
    /// グラフを <see cref="SlangMaterialCompiler"/> で lower → 生成 Slang を MeshMaterial テンプレートへ
    /// 差し込んだ PS を <c>Zen-ShaderCompiler</c> で DXIL 化し、パラメータブロック(既定値焼き込み)と
    /// 共に znasset の bulk へ格納する。payload は product blob('ZPRB'。C++ <c>MaterialProduct</c> から生成された
    /// <c>MaterialProductWriter</c>)= メタ(SourceHash/チャンク index/テクスチャ表)のみ。
    ///
    /// パラメータ値はソースに焼かれない(<see cref="SlangMaterialCompiler"/> がリフト済み)ため、
    /// **値の編集は SourceHash を変えず、グラフ構造の編集だけが再コンパイル/新 PSO になる**。
    /// パラメータブロックのレイアウトは生成 GeneratedMaterialParams と同じ自然パッキング
    /// (float=4B / float2=8B / float3=12B / float4=16B / テクスチャ=uint 4B、宣言順)。
    /// </summary>
    public sealed class MaterialCooker : AssetCooker<MaterialAsset>
    {
        // CacheStamp = 変換閉包の Tool Manifest ハッシュ(ComputeCacheStamp)。手動版号は無い —
        // v1〜v12 時代の手動 bump とその上げ忘れ事故(旧 DXIL とのデータ契約ズレで法線/UV 破綻・
        // GPU クラッシュ等)の履歴と教訓は AssetSystemV2_SerializationReview.md 追記(2026-07-31)を参照。
        public override string CacheStamp => SharedCacheStamp;

        /// <summary>インスタンス cooker が自分の版へ合成するための共有スタンプ(親の焼き工程の版)。</summary>
        internal static string SharedCacheStamp => GetCacheStamp();

        /// <summary>テスト用の継ぎ目: 中間キャッシュ(DXIL)を指定 stamp の鍵で引く(MaterialBake は internal)。</summary>
        public static byte[]? CompilePixelShaderCached(ZenEditor.Material.Compiler.SlangCompileResult compiled, string stamp, out string log)
            => MaterialBake.CompilePixelShaderCached(compiled, stamp, out log);

        /// <summary>テスト/ツール用の継ぎ目: この流れで受けたシェーダの要求を数え始める(<see cref="MaterialBake.CountShaderRequestsInThisFlow"/>)。</summary>
        public static Func<long> CountShaderRequestsInThisFlow() => MaterialBake.CountShaderRequestsInThisFlow();

        // スタンプはプロセス寿命で固定しない: エディタ常駐中に ZnShaders/*.slang を編集しても再 cook されない事故を防ぐ
        // (2026-09-27 監査)。シェーダソース+コンパイラの「署名」(パス/サイズ/更新時刻)が変わったときだけ内容を読み直す。
        private static readonly object s_stampGate = new();
        private static string? s_stampSignature;
        private static string? s_stamp;

        private static string GetCacheStamp()
        {
            string signature = ComputeShaderSourceSignature(SlangValidator.FindShaderSourceDirectory(), SlangValidator.FindShaderCompiler());
            lock (s_stampGate)
            {
                if (s_stamp != null && s_stampSignature == signature)
                {
                    return s_stamp;
                }
            }
            string stamp = ComputeCacheStamp();
            lock (s_stampGate)
            {
                s_stampSignature = signature;
                s_stamp = stamp;
                return stamp;
            }
        }

        /// <summary>
        /// シェーダモジュール群+コンパイラの署名(相対パス・サイズ・更新時刻)。内容は読まない(stat だけ)ので毎 cook 呼べる。
        /// 変われば <see cref="ComputeCacheStamp"/>(内容ハッシュ)を取り直す。
        /// </summary>
        public static string ComputeShaderSourceSignature(string? shaderSourceDirectory, string? compilerPath)
        {
            var hash = AssetHash.CreateIncremental();
            string? modulesDirectory = shaderSourceDirectory != null ? Path.Combine(shaderSourceDirectory, "ZnShaders") : null;
            if (modulesDirectory != null && Directory.Exists(modulesDirectory))
            {
                foreach (string file in Directory.EnumerateFiles(modulesDirectory, "*.slang", SearchOption.AllDirectories)
                    .OrderBy(f => Path.GetRelativePath(modulesDirectory, f), StringComparer.Ordinal))
                {
                    var info = new FileInfo(file);
                    hash.Append(Encoding.UTF8.GetBytes(
                        $"{Path.GetRelativePath(modulesDirectory, file).Replace('\\', '/')}|{info.Length}|{info.LastWriteTimeUtc.Ticks}\n"));
                }
            }
            if (compilerPath != null && File.Exists(compilerPath))
            {
                var tool = new FileInfo(compilerPath);
                hash.Append(Encoding.UTF8.GetBytes($"tool|{tool.Length}|{tool.LastWriteTimeUtc.Ticks}\n"));
            }
            return hash.ToHex();
        }

        private static string ComputeCacheStamp()
        {
            // CacheStamp = **変換閉包の Tool Manifest ハッシュ**。native cooker の ToolStamp(バイナリ 1 発)
            // と同原理 — cook 意味論の変更は必ず閉包内のどれかの成果物バイト列に現れるため手動版号は無い。
            // 唯一の false hit 源は**閉包の宣言漏れ** — cook が新しいアセンブリ/外部ツール/内容に
            // 依存したら、下の宣言へ必ず足すこと。
            //
            // モジュールルート = Zen-ShaderCompiler が import を解決するのと同じ Shaders/Private 配下。
            // パスファイル(Passes/)は import 不可能(cook 産物に焼かれない)ので対象外 = 過剰再 cook を防ぐ。
            string? compilerPath = SlangValidator.FindShaderCompiler();
            string? shaderSourceDirectory = SlangValidator.FindShaderSourceDirectory();
            string? modulesDirectory = shaderSourceDirectory != null
                ? Path.Combine(shaderSourceDirectory, "ZnShaders") : null;
            if (compilerPath == null || modulesDirectory == null || !Directory.Exists(modulesDirectory))
            {
                // コンパイラ/シェーダソースが見つからない環境では Compile 自体が失敗する(IsAvailable=false)
                // ため、固定値へ縮退してよい(誤った安定キーで stale を生まない: cook が走らない)。
                return "unavailable";
            }
            var content = AssetHash.CreateIncremental();
            foreach (string file in Directory.EnumerateFiles(modulesDirectory, "*.slang", SearchOption.AllDirectories)
                .OrderBy(f => Path.GetRelativePath(modulesDirectory, f), StringComparer.Ordinal))
            {
                content.Append(Encoding.UTF8.GetBytes(Path.GetRelativePath(modulesDirectory, file).Replace('\\', '/')));
                content.Append(File.ReadAllBytes(file));
            }
            return ToolManifest.Compute(
                assemblyAnchors:
                [
                    typeof(MaterialCooker),                    // ZenEditor.Material(モデル+lowering+cook)
                    typeof(AssetSerializer),                   // ZenEditor.Core(ZTFS/生成 ProductWriter/封筒/ドライバ)
                    typeof(ZenEditor.Mathematics.LinearColor), // 数学ミラー(wire 符号化)
                    typeof(ZenEditor.Primitives.AssetId),      // 識別子 wire
                ],
                toolFiles: [compilerPath],                     // Zen-ShaderCompiler(slang/DXC を内包)
                content.ToHex());                              // 焼き込むシェーダモジュール内容
        }

        public MaterialCooker(IAssetTypeRegistry types) : base(types) { }

        public override AssetCookResult Cook(MaterialAsset asset, AssetCookContext context)
        {
            // グラフ → 生成 Slang → DXIL×2 + パラメータブロック/表(インスタンスと共有する焼き工程)。
            if (!MaterialBake.TryBake(asset.ToGraph(), out MaterialBakeResult? bake, out IReadOnlyList<string> errors))
            {
                return AssetCookResult.Fail(errors.ToArray());
            }

            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            MaterialBake.Write(
                context.OutputPath,
                src.AssetId,
                src.AssetTypeId,
                bake!,
                bake!.ParamBlock,
                bake.Textures,
                bake.Compiled.Textures.Select(t => (AssetId)t.Texture));

            // 依存の手動宣言はしない — AssetCookDriver が product の ImportMap(Write が書いた Hard 行)から
            // 導出する。宣言と封筒の二重管理をここで持たないことが不変条件(ズレ防止)。
            return AssetCookResult.Ok(bake.Compiled.Diagnostics
                .Where(d => d.Severity == DiagnosticSeverity.Warning)
                .Select(d => d.Message)
                .Concat(bake.Warnings)
                .ToArray());
        }
    }
}
