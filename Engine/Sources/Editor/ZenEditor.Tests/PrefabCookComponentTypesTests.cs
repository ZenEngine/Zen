using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Prefab.Cook;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// エディタのスキーマ(ランタイムの SchemaDump)にある全コンポーネント型を、cook ツール(Zen-PrefabCookHost.dll)も組めること。
    /// 以前の cook ツールは Engine の型しか登録しておらず、ExposureEffect(RenderIntegration)などを含むレベルの cook が
    /// 「未知の型」で失敗した(Docs/Design/UeSceneComparison_Findings.md F-013)。コンポーネントを持つモジュールを足したのに
    /// cook ツールの依存へ足し忘れると、ここで型の名前つきで落ちる。
    /// </summary>
    public sealed class PrefabCookComponentTypesTests
    {
        [Fact]
        public void CookToolKnowsEveryComponentTypeInTheSchema()
        {
            string schema = FindSchema();
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromFile(schema);
            List<string> components = registry.Types.Values.OfType<ZnClass>()
                .Where(c => c.Constructible && DerivesFrom(registry, c, "EntityComponent"))
                .Select(c => c.Name)
                .OrderBy(n => n, StringComparer.Ordinal)
                .ToList();
            Assert.True(components.Count > 30, $"スキーマのコンポーネント型が少なすぎる({components.Count})。{schema} が古くないか");

            // cook ツールの構成: このテストと同じ Debug を使う(NativePrefabCook は最初の参照で場所を決めるので、その前に設定する)
            EngineTools.SetConfiguredCookToolsConfiguration(NativeConfiguration.Debug);
            Assert.True(PrefabCookComponentTypes.IsAvailable(out string? error), error);

            List<string> unknown = components.Where(n => !PrefabCookComponentTypes.IsKnown(n)).ToList();
            Assert.True(unknown.Count == 0,
                "cook ツールが組めないコンポーネント型: " + string.Join(", ", unknown)
                + "。そのモジュールを PrefabCookHost.sharpmake.cs の依存と PrefabCookHostApi.cpp の EnsureComponentTypesRegistered に足す");
        }

        [Fact]
        public void UnknownTypeIsReportedAsUnknown()
        {
            EngineTools.SetConfiguredCookToolsConfiguration(NativeConfiguration.Debug);
            Assert.True(PrefabCookComponentTypes.IsAvailable(out string? error), error);
            Assert.False(PrefabCookComponentTypes.IsKnown("NoSuchComponentForCookTest")); // 問い合わせが常に true を返していないこと
        }

        private static bool DerivesFrom(TypeRegistry registry, ZnClass cls, string baseName)
        {
            for (ZnClass? current = cls; current != null; current = current.BaseId is { } id ? registry.FindClass(id) : null)
            {
                if (current.Name == baseName)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>テストの exe から上へたどって Engine/Intermediate/Reflection/schema.json を探す(Verify.ps1 がビルド後に作り直す)。</summary>
        private static string FindSchema()
        {
            for (DirectoryInfo? dir = new(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, "Engine", "Intermediate", "Reflection", "schema.json");
                if (File.Exists(candidate))
                {
                    return candidate;
                }
            }
            throw new FileNotFoundException(
                "Engine/Intermediate/Reflection/schema.json が見つからない。Verify.ps1(ビルド後に SchemaDump を走らせる)か、"
                + "Zen-Entry.exe --unattended --run=SchemaDump --out=<それ> で作る");
        }
    }
}
