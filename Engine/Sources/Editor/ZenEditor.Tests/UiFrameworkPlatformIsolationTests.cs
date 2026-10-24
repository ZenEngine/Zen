using System;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using Xunit;

namespace ZenEditor.Tests
{
    /// <summary>
    /// UI 基盤(<c>ZenEditor.UI</c>)と汎用ウィジェット(<c>ZenEditor.Controls</c>)のプラットフォーム隔離。
    /// OS シェル連携(explorer で表示/関連付けで開く)は seam <c>IShellService</c> の背後で
    /// <c>ZenEditor.Platform.Windows.Ui</c> が実装する —— shell32 の P/Invoke が UI 層へ戻ったら即検出する。
    /// <para>
    /// 現状の例外(意図的に残している P/Invoke): HWND 埋め込み(<c>ExternalHwndHost</c>/<c>NativeAppHost</c> の
    /// user32/gdi32/kernel32)と <c>CursorWarp</c>(NumericBox のスクラブで画面端に達したカーソルを反対側へ巻く・user32)。これらは Avalonia に相当 API が無い
    /// ネイティブ窓ホスティングそのもので、seam 化は別課題。許可 DLL 集合を超えたら失敗する。
    /// </para>
    /// </summary>
    public sealed class UiFrameworkPlatformIsolationTests
    {
        private static readonly HashSet<string> AllowedNativeLibraries =
            new(StringComparer.OrdinalIgnoreCase) { "user32.dll", "gdi32.dll", "kernel32.dll" };

        [Theory]
        [InlineData("ZenEditor.UI")]
        [InlineData("ZenEditor.Controls")]
        public void UiAssembly_PInvokesOnlyWindowHostingLibraries(string assemblyName)
        {
            Assembly assembly = Assembly.Load(assemblyName);
            var offenders = assembly.GetTypes()
                .SelectMany(t => t.GetMethods(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                .Select(m => (Method: m, Import: m.GetCustomAttribute<DllImportAttribute>()))
                .Where(x => x.Import != null && !AllowedNativeLibraries.Contains(x.Import.Value))
                .Select(x => $"{x.Method.DeclaringType?.FullName}.{x.Method.Name} ({x.Import!.Value})")
                .ToList();
            Assert.True(offenders.Count == 0, "Unexpected P/Invoke in UI layer: " + string.Join(", ", offenders));
        }

        /// <summary>shell32 は UI 層に存在しない(IShellService の実装だけが持つ)。</summary>
        [Theory]
        [InlineData("ZenEditor.UI")]
        [InlineData("ZenEditor.Controls")]
        public void UiAssembly_HasNoShell32(string assemblyName)
        {
            Assembly assembly = Assembly.Load(assemblyName);
            bool any = assembly.GetTypes()
                .SelectMany(t => t.GetMethods(BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
                .Any(m => m.GetCustomAttribute<DllImportAttribute>() is { } d
                          && d.Value.Equals("shell32.dll", StringComparison.OrdinalIgnoreCase));
            Assert.False(any);
        }
    }
}
