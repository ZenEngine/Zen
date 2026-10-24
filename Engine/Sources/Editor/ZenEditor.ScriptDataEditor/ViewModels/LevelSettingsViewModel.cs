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
        [DisplayName("Experience")]
        [Category("Game")]
        [Description("Inherit = プロジェクト設定の既定に任せる / Use = 下の Experience を使う / None = 構成なし(参加者も GameRules も作らない。描画・物理だけのテスト用)")]
        public ExperienceChoice Experience { get; set; }

        [DisplayName("Default experience")]
        [Category("Game")]
        [Description("Experience が Use のときに使う Experience(ScriptData 資産。ExperienceDefinition)")]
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
            LevelSettings current = _settings.Get(_document);
            _page = new LevelSettingsPage
            {
                Experience = current.Experience,
                DefaultExperience = new HardAssetId<ScriptDataAsset>(current.DefaultExperience),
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
                // 資産を選んだら「指定」にする(継承のまま資産だけ選んでも効かない、を避ける)。
                ExperienceChoice choice = _page.Experience == ExperienceChoice.Inherit && _page.DefaultExperience.IsValid
                    ? ExperienceChoice.Use
                    : _page.Experience;
                _settings.SetExperience(_document, choice, _page.DefaultExperience.Value);
            }
            finally
            {
                _writing = false;
            }
        }

        // よそ(スクリプト・別のタブ)からの変更は表示を作り直して追従する。自分の書き込みでも、正規化(資産を選んだら指定・
        // 指定以外では資産を持たない)で表示と食い違ったら作り直す。
        private void OnSettingsChanged(EntityDocument document)
        {
            if (!ReferenceEquals(document, _document))
            {
                return;
            }
            LevelSettings current = _settings.Get(document);
            if (!_writing || _page == null || _page.Experience != current.Experience
                || _page.DefaultExperience.Value != current.DefaultExperience)
            {
                Avalonia.Threading.Dispatcher.UIThread.Post(Rebuild); // 詳細パネルの編集中の通知の中で作り直さない
            }
        }
    }
}
