using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using ZenEditor.Core.Assets;

namespace ZenEditor.UiLayout
{
    /// <summary>
    /// ウィジェット 1 型の「作法」。答えは C++ のウィジェット自身(<c>GetMaxDataChildren</c> /
    /// <c>GetChildSlotFields</c> / <c>ZEN_UI_REGISTER_WIDGET_PALETTE</c>)で、ここは受け取った値を持つだけ。
    /// </summary>
    /// <param name="TypeName">リフレクションの型名(= マークアップの type)。</param>
    /// <param name="PalettePath">パレットの "カテゴリ/表示名"。null = パレット外(マークアップには書ける)。</param>
    /// <param name="MaxChildren">データから受け取れる子の数。null = 上限なし、0 = 子を持たない。</param>
    /// <param name="SlotFields">子の <c>UiLayoutParams</c> のうち、この型が配置に使うフィールド名。</param>
    public sealed record UiWidgetDescriptor(
        string TypeName, string? PalettePath, int? MaxChildren, IReadOnlySet<string> SlotFields)
    {
        /// <summary>
        /// パレットから置いたときの 1 ノードのマークアップ(C++ <c>ApplyDesignerDefaults</c> 適用済み)。null = スキーマ既定のまま。
        /// 既定値のままだと大きさ 0 や空文字で見えない型が、置いた直後から見える値を持つ(UMG と同じ)。
        /// </summary>
        public string? TemplateMarkup { get; init; }

        public bool AcceptsChildren => MaxChildren is not 0;

        /// <summary>子をあと <paramref name="additional"/> 個置けるか(現在 <paramref name="current"/> 個)。</summary>
        public bool CanTakeChildren(int current, int additional = 1) =>
            MaxChildren is not { } max || current + additional <= max;

        public string PaletteCategory =>
            PalettePath is { } path && path.LastIndexOf('/') is var slash and > 0 ? path[..slash] : string.Empty;

        public string PaletteName =>
            PalettePath is { } path ? path[(path.LastIndexOf('/') + 1)..] : TypeName;
    }

    /// <summary>登録済みウィジェットの作法の一覧(UI レイアウトエディタのパレット・配置判定・Slot 欄)。</summary>
    public interface IUiWidgetCatalog
    {
        IReadOnlyList<UiWidgetDescriptor> Widgets { get; }

        /// <summary>読めなかった理由(読めていれば null)。読めないときは <see cref="Widgets"/> が空。</summary>
        string? Error { get; }

        UiWidgetDescriptor? Find(string typeName);
    }

    /// <summary>
    /// <see cref="IUiWidgetCatalog"/> の実装。中身は <c>ZenDescribeUiWidgets</c>(C++ <c>UiWidgetCatalog::DescribeToJson</c>)
    /// の JSON をそのまま読んだもの —— C# 側に「どの型が何個の子を持てるか」の表を作らない。
    /// </summary>
    public sealed class UiWidgetCatalog : IUiWidgetCatalog
    {
        /// <summary>読める形式の版(C++ <c>UiWidgetCatalog::kVersion</c>)。</summary>
        public const int SupportedVersion = 1;

        private readonly Dictionary<string, UiWidgetDescriptor> _byName;

        private UiWidgetCatalog(IReadOnlyList<UiWidgetDescriptor> widgets, string? error)
        {
            Widgets = widgets;
            Error = error;
            _byName = widgets.ToDictionary(w => w.TypeName, StringComparer.Ordinal);
        }

        public IReadOnlyList<UiWidgetDescriptor> Widgets { get; }

        public string? Error { get; }

        public UiWidgetDescriptor? Find(string typeName) => _byName.GetValueOrDefault(typeName);

        public static UiWidgetCatalog Unavailable(string error) => new(Array.Empty<UiWidgetDescriptor>(), error);

        /// <summary>ネイティブの JSON を読む。形式が違えば <see cref="Unavailable"/> を返す。</summary>
        public static UiWidgetCatalog Parse(string json)
        {
            try
            {
                using JsonDocument document = JsonDocument.Parse(json);
                JsonElement root = document.RootElement;
                if (!root.TryGetProperty("version", out JsonElement version) || version.GetInt32() != SupportedVersion)
                {
                    return Unavailable($"Unsupported widget catalog version (expected {SupportedVersion}).");
                }
                var widgets = new List<UiWidgetDescriptor>();
                foreach (JsonElement w in root.GetProperty("widgets").EnumerateArray())
                {
                    int max = w.GetProperty("maxChildren").GetInt32();
                    var slots = new HashSet<string>(StringComparer.Ordinal);
                    foreach (JsonElement field in w.GetProperty("slotFields").EnumerateArray())
                    {
                        slots.Add(field.GetString()!);
                    }
                    widgets.Add(new UiWidgetDescriptor(
                        w.GetProperty("type").GetString()!,
                        w.TryGetProperty("palette", out JsonElement palette) ? palette.GetString() : null,
                        max < 0 ? null : max,
                        slots)
                    {
                        TemplateMarkup = w.TryGetProperty("template", out JsonElement template) ? template.GetString() : null,
                    });
                }
                return new UiWidgetCatalog(widgets, null);
            }
            catch (Exception ex) when (ex is JsonException or KeyNotFoundException or InvalidOperationException or FormatException)
            {
                return Unavailable($"Widget catalog is malformed: {ex.Message}");
            }
        }

        /// <summary><c>Zen-UiLayoutCookHost.dll</c> に問い合わせる(cook と同じ DLL)。見つからなければ理由付きの空カタログ。</summary>
        public static UiWidgetCatalog LoadNative()
        {
            if (!NativeUiLayoutCook.IsAvailable(out string? error))
            {
                return Unavailable(error!);
            }
            try
            {
                int length = NativeUiLayoutCook.ZenDescribeUiWidgets(null, 0);
                if (length < 0)
                {
                    return Unavailable("ZenDescribeUiWidgets failed.");
                }
                var buffer = new byte[length + 1];
                if (NativeUiLayoutCook.ZenDescribeUiWidgets(buffer, buffer.Length) != length)
                {
                    return Unavailable("ZenDescribeUiWidgets returned an inconsistent length.");
                }
                return Parse(Encoding.UTF8.GetString(buffer, 0, length));
            }
            catch (Exception ex) when (ex is EntryPointNotFoundException or DllNotFoundException or BadImageFormatException)
            {
                // 古い DLL(エクスポート追加前)を掴んでいる等。エンジンツールの再ビルドで直る。
                return Unavailable($"Zen-UiLayoutCookHost.dll does not provide the widget catalog ({ex.GetType().Name}). Rebuild engine tools.");
            }
        }
    }
}
