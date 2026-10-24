using ZenEditor.Reflection;
using ZenEditor.UiLayout;

namespace ZenEditor.UiLayoutEditor.TestSupport
{
    /// <summary>
    /// UI レイアウトエディタのテスト用スキーマとウィジェット作法(ZenEditor.Tests と ZenEditor.UITests で共有・リンク)。
    /// 作法の JSON はネイティブ <c>UiWidgetCatalog::DescribeToJson</c> と同じ形・同じ答え(C++ 側の宣言を写したもの)。
    /// </summary>
    public static class UiLayoutTestFixture
    {
        public const string CatalogJson = """
            {"version":1,"widgets":[
              {"type":"UiOverlay","palette":"Layout/Overlay","maxChildren":-1,"slotFields":["margin","anchors","anchorOffset"]},
              {"type":"UiStackPanel","palette":"Layout/Stack Panel","maxChildren":-1,"slotFields":["margin","crossAlignment","flexGrow"]},
              {"type":"UiTextBlock","palette":"Common/Text","maxChildren":0,"slotFields":[],
               "template":"{\"type\":\"UiTextBlock\",\"properties\":{\"_text\":\"Text\"}}"},
              {"type":"UiButton","palette":"Common/Button","maxChildren":1,"slotFields":["margin","horizontalAlignment","verticalAlignment"]},
              {"type":"UiScrollBox","palette":"Layout/Scroll Box","maxChildren":1,"slotFields":[]},
              {"type":"UiGrid","palette":"Layout/Grid","maxChildren":-1,"slotFields":["margin","crossAlignment","gridRow","gridColumn","gridRowSpan","gridColumnSpan"]},
              {"type":"UiMenuItem","maxChildren":0,"slotFields":[]}
            ]}
            """;

        public static IUiWidgetCatalog Catalog() => UiWidgetCatalog.Parse(CatalogJson);

        public static TypeRegistry Registry() => new("ui-test", new ZnType[]
        {
            new ZnStruct
            {
                Id = "Vector2f",
                Name = "Vector2f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                },
            },
            new ZnStruct
            {
                Id = "UiLayoutParams",
                Name = "UiLayoutParams",
                Fields = new[]
                {
                    new Property { Name = "margin", Type = ZnTypeRef.Float },
                    new Property { Name = "anchors", Type = ZnTypeRef.Float },
                    new Property { Name = "anchorOffset", Type = ZnTypeRef.Struct("Vector2f") },
                    new Property { Name = "crossAlignment", Type = ZnTypeRef.Int },
                    new Property { Name = "flexGrow", Type = ZnTypeRef.Float },
                    new Property { Name = "gridRow", Type = ZnTypeRef.Int },
                    new Property { Name = "gridColumn", Type = ZnTypeRef.Int },
                    new Property { Name = "gridRowSpan", Type = ZnTypeRef.Int },
                    new Property { Name = "gridColumnSpan", Type = ZnTypeRef.Int },
                    new Property { Name = "dock", Type = ZnTypeRef.Int },
                    new Property { Name = "horizontalAlignment", Type = ZnTypeRef.Int },
                    new Property { Name = "verticalAlignment", Type = ZnTypeRef.Int },
                },
            },
            new ZnClass
            {
                Id = "UiWidget",
                Name = "UiWidget",
                Fields = new[]
                {
                    new Property { Name = "_semanticName", Type = ZnTypeRef.String },
                    new Property { Name = "_layoutParams", Type = ZnTypeRef.Struct("UiLayoutParams") },
                    new Property { Name = "_enabled", Type = ZnTypeRef.Bool },
                },
            },
            new ZnClass { Id = "UiPanel", Name = "UiPanel", BaseId = "UiWidget" },
            new ZnClass { Id = "UiOverlay", Name = "UiOverlay", BaseId = "UiPanel" },
            new ZnClass
            {
                Id = "UiStackPanel",
                Name = "UiStackPanel",
                BaseId = "UiPanel",
                Fields = new[] { new Property { Name = "_spacing", Type = ZnTypeRef.Float } },
            },
            new ZnClass { Id = "UiGrid", Name = "UiGrid", BaseId = "UiPanel" },
            new ZnClass { Id = "UiContentWidget", Name = "UiContentWidget", BaseId = "UiWidget" },
            new ZnClass { Id = "UiButton", Name = "UiButton", BaseId = "UiContentWidget" },
            new ZnClass { Id = "UiScrollBox", Name = "UiScrollBox", BaseId = "UiWidget" },
            new ZnClass
            {
                Id = "UiTextBlock",
                Name = "UiTextBlock",
                BaseId = "UiWidget",
                Fields = new[] { new Property { Name = "_text", Type = ZnTypeRef.String } },
            },
            new ZnClass { Id = "UiMenuItem", Name = "UiMenuItem", BaseId = "UiWidget" },
        });

        /// <summary>ルートだけの空レイアウト(新規アセットと同じ形)。</summary>
        public const string EmptyOverlayMarkup = "{ \"type\": \"UiOverlay\", \"properties\": {} }";
    }
}
