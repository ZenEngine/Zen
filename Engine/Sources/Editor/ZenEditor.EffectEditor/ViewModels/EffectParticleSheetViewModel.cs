using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Controls.Models.TreeDataGrid;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Inspect;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>
    /// 属性スプレッドシート(EffectSystem.md §6): プレビューの粒を読み戻し、Part ごとに「粒 = 行 / 属性の成分 = 列」の表で見せる。
    /// 属性の配置は軽い検査の解析結果(cook と同じ)で読む。止める(Pause)と止めた瞬間の粒、Capture でその瞬間の粒。
    /// 列見出しのクリックで並べ替え(NaN・最大値の粒を探す)。
    /// </summary>
    public sealed partial class EffectParticleSheetViewModel : ObservableObject
    {
        private IReadOnlyList<EffectPartPlan> _plans = Array.Empty<EffectPartPlan>();
        private EffectParticleSnapshot? _snapshot;

        /// <summary>Part の名前(解析結果の並び = ランタイムの並び。参照から展開した Part は「参照名/Part 名」)。</summary>
        public ObservableCollection<string> PartNames { get; } = new();

        [ObservableProperty] public partial int SelectedPart { get; set; }

        /// <summary>表(TreeDataGrid のソース。列は Part の属性で変わる)。</summary>
        [ObservableProperty] public partial FlatTreeDataGridSource<EffectParticleRow>? Source { get; set; }

        /// <summary>表の上の一行(時刻・生存数・NaN の数・切り詰め)。</summary>
        [ObservableProperty] public partial string Summary { get; set; } = "Capture or pause the preview to see the particles.";

        /// <summary>読めなかった理由(プレビューが別の版を流している等)。</summary>
        [ObservableProperty] public partial string? Problem { get; set; }

        public bool HasProblem => Problem != null;

        /// <summary>今の表(Operations / テストが読む。UI スレッド)。</summary>
        public EffectParticleSheet? Sheet { get; private set; }

        /// <summary>今の Part の配置(解析結果)と最新のスナップショット(Operations も同じもので表を作る)。</summary>
        public IReadOnlyList<EffectPartPlan> Plans => _plans;

        public EffectParticleSnapshot? LastSnapshot => _snapshot;

        partial void OnProblemChanged(string? value) => OnPropertyChanged(nameof(HasProblem));

        partial void OnSelectedPartChanged(int value) => Rebuild();

        /// <summary>解析結果が変わった(編集のたび)。Part の並びと配置を差し替えて表を読み直す。</summary>
        public void SetLayout(IReadOnlyList<string> partNames, IReadOnlyList<EffectPartPlan> plans)
        {
            _plans = plans;
            if (!PartNames.SequenceEqual(partNames))
            {
                int keep = SelectedPart;
                PartNames.Clear();
                foreach (string name in partNames)
                {
                    PartNames.Add(name);
                }
                SelectedPart = PartNames.Count == 0 ? -1 : Math.Clamp(keep, 0, PartNames.Count - 1);
            }
            Rebuild();
        }

        /// <summary>ランタイムから粒が届いた。</summary>
        public void Apply(EffectParticleSnapshot snapshot)
        {
            _snapshot = snapshot;
            Rebuild();
        }

        private void Rebuild()
        {
            int index = SelectedPart;
            if (_snapshot == null || index < 0 || index >= _plans.Count)
            {
                Sheet = null;
                Source = null;
                Problem = null;
                return;
            }
            if (index >= _snapshot.Parts.Count)
            {
                Sheet = null;
                Source = null;
                Problem = "The preview has fewer parts than this effect. Turn on Live (or save), then capture again.";
                return;
            }
            EffectParticleSheet sheet = EffectParticleSheetBuilder.Build(_plans[index], _snapshot.Parts[index]);
            Sheet = sheet;
            Problem = sheet.Problem;
            string time = string.Create(CultureInfo.InvariantCulture, $"t = {_snapshot.Time:0.000}s (step {_snapshot.Step})");
            string rows = sheet.Truncated ? $"showing {sheet.Rows.Count} of {sheet.Alive}" : $"{sheet.Alive} alive";
            string nan = sheet.NanRows > 0 ? $" · {sheet.NanRows} with NaN" : string.Empty;
            Summary = $"{time} · {rows} / {sheet.Capacity}{nan}";
            Source = sheet.Problem == null ? BuildSource(sheet) : null;
        }

        private static FlatTreeDataGridSource<EffectParticleRow> BuildSource(EffectParticleSheet sheet)
        {
            var source = new FlatTreeDataGridSource<EffectParticleRow>(sheet.Rows);
            source.Columns.Add(new TextColumn<EffectParticleRow, int>("#", r => r.Index,
                options: new TextColumnOptions<EffectParticleRow>
                {
                    CompareAscending = (a, b) => (a?.Index ?? 0).CompareTo(b?.Index ?? 0),
                    CompareDescending = (a, b) => (b?.Index ?? 0).CompareTo(a?.Index ?? 0),
                }));
            for (int c = 0; c < sheet.Columns.Count; c++)
            {
                int column = c;
                EffectParticleColumn info = sheet.Columns[c];
                source.Columns.Add(new TextColumn<EffectParticleRow, string>(info.Header, r => r.Texts[column],
                    options: new TextColumnOptions<EffectParticleRow>
                    {
                        // 数値で並べる(NaN / Inf は昇順・降順どちらでも先頭 = 問題の粒を最初に見せる)。
                        CompareAscending = (a, b) => CompareValue(a, b, column, descending: false),
                        CompareDescending = (a, b) => CompareValue(a, b, column, descending: true),
                        TextAlignment = Avalonia.Media.TextAlignment.Right,
                    }));
            }
            return source;
        }

        private static int CompareValue(EffectParticleRow? a, EffectParticleRow? b, int column, bool descending)
        {
            double x = a?.Values[column] ?? double.NaN;
            double y = b?.Values[column] ?? double.NaN;
            bool xNan = !double.IsFinite(x);
            bool yNan = !double.IsFinite(y);
            if (xNan || yNan)
            {
                return xNan == yNan ? 0 : xNan ? -1 : 1; // 非有限を先頭へ(問題の粒を最初に見せる)
            }
            return descending ? y.CompareTo(x) : x.CompareTo(y);
        }
    }
}
