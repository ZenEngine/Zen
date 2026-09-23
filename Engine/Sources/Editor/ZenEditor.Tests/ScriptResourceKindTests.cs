using System;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// C# スクリプトの <c>ResourceKind</c>(Managed/ZenManaged/ScriptTypes.cs)が C++ の Res*::kTypeId と一致すること。
    /// 値は正典型名の FNV-1a 32 で、スクリプトのスキーマ(resourceTypeId)経由でエディタのアセットピッカーの型制約に使われる。
    /// 旧 4CC のまま残っていて型制約が効かなかった不具合(2026-09-23 修正)の再発防止。ZenEditor.Tests は ZenManaged を参照しないので、
    /// 両言語のソースを突き合わせる: enum メンバ ResXxx → Engine/Public/ZnEngine/Assets/ResXxx.h の ZN_ASSET_TYPE。
    /// </summary>
    public class ScriptResourceKindTests
    {
        private static readonly Regex EnumMember = new(@"^\s*(Res\w+)\s*=\s*0x([0-9A-Fa-f]+)u", RegexOptions.Multiline);
        private static readonly Regex AssetTypeLiteral = new(@"ZN_ASSET_TYPE\(\s*u8""([^""]+)""\s*\)");
        private static readonly Regex AssetTypeConstant = new(@"ZN_ASSET_TYPE\(\s*AssetTypeNames::(\w+)\s*\)");

        private static string SourcesRoot()
        {
            for (DirectoryInfo? dir = new(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, "Engine", "Sources");
                if (File.Exists(Path.Combine(candidate, "Managed", "ZenManaged", "ScriptTypes.cs")))
                {
                    return candidate;
                }
            }
            throw new DirectoryNotFoundException("Engine/Sources が見つかりません。");
        }

        private static uint Fnv1a32(string name)
        {
            uint hash = 2166136261u;
            foreach (byte b in Encoding.UTF8.GetBytes(name))
            {
                hash ^= b;
                hash *= 16777619u;
            }
            return hash;
        }

        /// <summary>ヘッダ群から <c>class {name}</c> の宣言を探し、次のクラス宣言(か末尾)までの本文を返す。</summary>
        private static string? FindClassBody(string directory, string name)
        {
            var declaration = new Regex($@"\bclass\s+{Regex.Escape(name)}\b(?!\s*;)");
            foreach (string header in Directory.EnumerateFiles(directory, "*.h", SearchOption.AllDirectories))
            {
                string text = File.ReadAllText(header);
                Match match = declaration.Match(text);
                if (!match.Success)
                {
                    continue;
                }
                Match next = new Regex(@"\bclass\s+\w+").Match(text, match.Index + match.Length);
                return text[match.Index..(next.Success ? next.Index : text.Length)];
            }
            return null;
        }

        [Fact]
        public void ResourceKindValuesMatchNativeAssetTypeIds()
        {
            string root = SourcesRoot();
            string scriptTypes = File.ReadAllText(Path.Combine(root, "Managed", "ZenManaged", "ScriptTypes.cs"));
            string typeNames = File.ReadAllText(Path.Combine(root, "Asset", "Public", "ZnAsset", "AssetTypeNames.h"));
            MatchCollection members = EnumMember.Matches(scriptTypes);
            Assert.NotEmpty(members);

            foreach (Match member in members)
            {
                string name = member.Groups[1].Value;
                uint value = Convert.ToUInt32(member.Groups[2].Value, 16);
                // クラス宣言(class {name})を Assets/*.h から探し、そのクラス本体の ZN_ASSET_TYPE を読む
                // (1 ヘッダに複数の Res* を置く場合がある = ResCurve.h の ResCurveFloat / Vector / LinearColor)。
                string? text = FindClassBody(Path.Combine(root, "Engine", "Public", "ZnEngine", "Assets"), name);
                Assert.True(text != null, $"{name}: C++ の class {name} が見つかりません(マーカー名は Res* の型名と一致させる規約)。");

                string? canonical = null;
                if (AssetTypeLiteral.Match(text) is { Success: true } literal)
                {
                    canonical = literal.Groups[1].Value;
                }
                else if (AssetTypeConstant.Match(text) is { Success: true } constant)
                {
                    Match definition = Regex.Match(typeNames,
                        $@"\b{Regex.Escape(constant.Groups[1].Value)}\s*\{{\s*u8""([^""]+)""");
                    Assert.True(definition.Success, $"{name}: AssetTypeNames::{constant.Groups[1].Value} の定義が見つかりません。");
                    canonical = definition.Groups[1].Value;
                }
                Assert.True(canonical != null, $"{name}: class {name} に ZN_ASSET_TYPE がありません。");
                Assert.True(Fnv1a32(canonical!) == value,
                    $"{name} = 0x{value:X8} は C++ の型 ID と一致しません(正典型名 \"{canonical}\" の FNV-1a 32 = 0x{Fnv1a32(canonical!):X8})。");
            }
        }
    }
}
