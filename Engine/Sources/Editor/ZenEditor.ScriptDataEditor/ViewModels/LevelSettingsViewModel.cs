using System;
using System.ComponentModel;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection.Config;
using ZenEditor.ScriptData;
using ZenEditor.UI;

namespace ZenEditor.ScriptDataEditor.ViewModels
{
    /// <summary>
    /// 詳細パネルに出すレベル設定の形(編集用の写し)。Experience は ScriptData 資産を選ぶ(アセットピッカー)。
    /// 真実は <see cref="LevelSettingsExtension"/> 側で、ここは表示と入力の窓口。
    /// </summary>
    public sealed class LevelSettingsPage
    {
        [DisplayName("Default experience")]
        [Category("Game")]
        [Description("このレベルを Play したときの既定の Experience(ScriptData 資産。ExperienceDefinition)。空ならプロジェクト設定の既定")]
        public HardAssetId<ScriptDataAsset> DefaultExperience { get; set; }
    }

    /// <summary>
    /// Window &gt; Level Settings のタブ(Docs/Design/GameFramework.md §3)。開いているレベルの設定を編集し、変更を
    /// <see cref="LevelSettingsExtension"/> へ書く(レベルが dirty になる。Undo には載せない = ほかのレベル拡張と同じ)。
    /// レベルを切り替えると追従する。
    /// </summary>
    public sealed partial class LevelSettingsViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly ISceneService _scene;
        private readonly LevelSettingsExtension _settings;
        private readonly IClipboardService? _clipboard;
        private readonly IPropertyEditorRegistry _editors;
        private LevelSettingsPage? _page;
        private EntityDocument? _document;
        private bool _writing;

        public LevelSettingsViewModel(ISceneService scene, LevelSettingsExtension settings,
            IPropertyEditorRegistry editors, IClipboardService? clipboard = null)
        {
            _scene = scene;
            _settings = settings;
            _editors = editors;
            _clipboard = clipboard;
            _scene.ActiveSceneChanged += Rebuild;
            _settings.Changed += OnSettingsChanged;
            Rebuild();
        }

        public string TabTitle => "Level Settings";

        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        /// <summary>詳細パネル(レベルが無ければ null)。</summary>
        [ObservableProperty]
        public partial DetailPanelViewModel? Details { get; set; }

        /// <summary>レベルが開かれていないときの案内(空 = 表示しない)。</summary>
        [ObservableProperty]
        public partial string Notice { get; set; } = string.Empty;

        public void Detach()
        {
            _scene.ActiveSceneChanged -= Rebuild;
            _settings.Changed -= OnSettingsChanged;
            if (Details != null)
            {
                Details.ValueChanged -= OnValueChanged;
            }
        }

        private void Rebuild()
        {
            if (Details != null)
            {
                Details.ValueChanged -= OnValueChanged;
            }
            _document = _scene.ActiveDocument;
            if (_document == null)
            {
                _page = null;
                Details = null;
                Notice = "レベルが開かれていません。";
                return;
            }
            Notice = string.Empty;
            _page = new LevelSettingsPage
            {
                DefaultExperience = new HardAssetId<ScriptDataAsset>(_settings.Get(_document).DefaultExperience),
            };
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(LevelSettingsPage));
            var details = new DetailPanelViewModel(null, schema.Registry, new SelectionService(), _clipboard, editors: _editors);
            details.SetObject(schema.Root, new NativeTarget(_page));
            details.ValueChanged += OnValueChanged;
            Details = details;
        }

        // 詳細パネルの入力 → レベル拡張(同値なら何もしない)。
        private void OnValueChanged()
        {
            if (_document == null || _page == null)
            {
                return;
            }
            _writing = true;
            try
            {
                _settings.SetDefaultExperience(_document, _page.DefaultExperience.Value);
            }
            finally
            {
                _writing = false;
            }
        }

        // よそ(スクリプト・別のタブ)からの変更は表示を作り直して追従する。
        private void OnSettingsChanged(EntityDocument document)
        {
            if (!_writing && ReferenceEquals(document, _document))
            {
                Rebuild();
            }
        }
    }
}
