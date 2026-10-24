using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Generated.Cpp;
using ZenEditor.Reflection;

namespace ZenEditor.ScriptData.Cook
{
    /// <summary>
    /// ScriptData 資産を cook する: 編集表現 → <c>ScriptDataProduct</c>(ZPRB。型名 + ZTFS の値)。Docs/Design/ScriptData.md §4。
    /// <list type="bullet">
    ///   <item>型の検査(スクリプト型 schema があるとき): 見つからない・ScriptData の派生でない・抽象はエラー。旧名は正典名へ書き換えて警告。</item>
    ///   <item>値の中の型参照(SubclassOf)を検査する(解決できない・制約の派生でない・抽象はエラー)。</item>
    ///   <item>値の中のアセット参照を Hard の依存(Imports)にする。ZTFS のバイト列は自動の依存収集に乗らないので、cooker が明示する。</item>
    ///   <item>schema が無い構成(ランタイムが一度もスクリプトを読んでいない CLI 等)は検査せずに通して警告する。</item>
    /// </list>
    /// </summary>
    public sealed class ScriptDataCooker : AssetCooker<ScriptDataAsset>
    {
        private readonly TypeRegistry? _reflection;

        /// <summary>変換閉包 = この cooker のコード + product レイアウト。</summary>
        public override string CacheStamp => $"ScriptDataCooker/1/{ScriptDataProductWriter.ProductVersion:X8}";

        /// <param name="reflection">スクリプト型を含む型レジストリ(null = 型を検査しない)。</param>
        public ScriptDataCooker(IAssetTypeRegistry types, TypeRegistry? reflection = null) : base(types) => _reflection = reflection;

        public override AssetCookResult Cook(ScriptDataAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            var errors = new List<string>();
            var warnings = new List<string>();
            ScriptDataProductWriter? writer = Build(asset, _reflection, errors, warnings);
            if (writer == null)
            {
                return AssetCookResult.Fail(errors.ToArray());
            }
            byte[] payload = writer.Build();

            var header = new AssetFileHeader
            {
                AssetId = src.AssetId,
                AssetTypeId = src.AssetTypeId,
                SchemaVersion = ScriptDataProductWriter.ProductVersion,
                IsProduct = true,
            };
            // 値が参照するアセットを Hard の依存として宣言する(ランタイムが ScriptData と一緒に読み込む)。
            List<AssetId> dependencies = Dependencies(asset);
            header.Imports.AddRange(dependencies.Select(static d => new AssetImport(d, AssetRefKind.Hard)));

            string? directory = Path.GetDirectoryName(context.OutputPath);
            if (!string.IsNullOrEmpty(directory)) { Directory.CreateDirectory(directory); }
            File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));
            return AssetCookResult.Ok(dependencies, warnings.ToArray());
        }

        /// <summary>
        /// 編集表現 → product writer(ファイル I/O なし。テストがここを共有する)。検査に失敗したら errors を埋めて null。資産は書き換えない。
        /// </summary>
        public static ScriptDataProductWriter? Build(ScriptDataAsset asset, TypeRegistry? reflection, List<string> errors, List<string> warnings)
        {
            if (string.IsNullOrEmpty(asset.TypeName))
            {
                errors.Add("ScriptData の型が指定されていません。");
                return null;
            }
            string typeName = asset.TypeName;
            if (reflection == null)
            {
                warnings.Add($"スクリプト型 schema が無いため、型 {typeName} と値を検査せずに cook しました。");
            }
            else
            {
                ZnClass? cls = reflection.FindClass(typeName);
                if (cls == null)
                {
                    errors.Add($"ScriptData の型 {typeName} が見つかりません(改名したなら [FormerName] を付けてください)。");
                    return null;
                }
                if (!TypeReferences.DerivesFrom(reflection, cls, ScriptDataAsset.BaseTypeName))
                {
                    errors.Add($"{typeName} は ScriptData の派生ではありません。");
                    return null;
                }
                if (!cls.Constructible)
                {
                    errors.Add($"{typeName} は作れない型です(抽象)。");
                    return null;
                }
                if (reflection.TryGetRenamed(typeName, out string canonical))
                {
                    warnings.Add($"型 {typeName} は {canonical} に改名されています(正典名で cook しました。資産を保存し直すと新名になります)。");
                    typeName = canonical;
                }
                if (asset.Values.Length > 0)
                {
                    StructValue values = ScriptDataTypes.Decode(reflection, cls, asset.Values);
                    foreach ((string path, string value, TypeReferenceStatus status) in
                        TypeReferences.Validate(reflection, reflection.GetAllFields(cls), values))
                    {
                        errors.Add($"{path} = {value}: {TypeReferences.Describe(status, "型参照の制約")}");
                    }
                    if (errors.Count > 0)
                    {
                        return null;
                    }
                }
            }
            var writer = new ScriptDataProductWriter { TypeName = typeName };
            writer.Values.AddRange(asset.Values);
            return writer;
        }

        /// <summary>値の中のアセット参照(Hard の依存)。写し(References)ではなく値そのものから取る=写しの取り忘れに影響されない。</summary>
        public static List<AssetId> Dependencies(ScriptDataAsset asset)
            => asset.Values.Length == 0
                ? new List<AssetId>()
                : AssetReferenceScanner.ScanPayload(asset.Values).OrderBy(static id => id.ToString(), System.StringComparer.Ordinal).ToList();
    }
}
