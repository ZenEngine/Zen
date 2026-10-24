using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>プレビュー下の指標 1 行(Part)。</summary>
    public sealed partial class EffectPartStatsRow : ObservableObject
    {
        public EffectPartStatsRow(string name) => Name = name;

        public string Name { get; }

        [ObservableProperty] public partial string Alive { get; set; } = "—";
        [ObservableProperty] public partial double Fill { get; set; }
        [ObservableProperty] public partial string Spawned { get; set; } = "—";
        [ObservableProperty] public partial string Peak { get; set; } = "—";
        [ObservableProperty] public partial string Memory { get; set; } = string.Empty;
        [ObservableProperty] public partial string Problems { get; set; } = string.Empty;
        [ObservableProperty] public partial bool HasProblems { get; set; }
    }

    /// <summary>Channel 1 本の指標。</summary>
    public sealed partial class EffectChannelStatsRow : ObservableObject
    {
        public EffectChannelStatsRow(string name) => Name = name;

        public string Name { get; }

        [ObservableProperty] public partial string Text { get; set; } = "—";
        [ObservableProperty] public partial bool HasProblems { get; set; }
    }

    /// <summary>Part 1 つの統計(ランタイムから届いた値。IPC の型に依存しない形)。</summary>
    public readonly record struct EffectPartStatsSample(
        uint Capacity, uint Alive, uint SpawnedPerSecond, uint NanCount, uint MaxAlive, bool HasBounds, bool OutOfBounds);

    public readonly record struct EffectChannelStatsSample(uint Written, uint Overflow, uint DroppedByGeneration);

    /// <summary>
    /// プレビュー(中央)の操作と指標(EffectSystem.md §6)。操作 = 流し直す / 消えたら繰り返す / 床 / 編集をそのまま映す(ライブ)。
    /// 指標 = Part ごとの生存数(容量に対する割合)・生まれる速さ・流し直してからの最大・NaN・bounds のはみ出し・メモリ、
    /// Channel の書き込みと溢れ。値はランタイムから約 4 回 / 秒で届く(<see cref="Apply"/>)。
    /// 操作の送り先は持ち主(EffectPreviewSession)が <see cref="StateChanged"/> で受ける。
    /// </summary>
    public sealed partial class EffectPreviewViewModel : ObservableObject
    {
        private uint _restartSeq;
        private uint _snapshotSeq;

        public ObservableCollection<EffectPartStatsRow> Parts { get; } = new();

        public ObservableCollection<EffectChannelStatsRow> Channels { get; } = new();

        [ObservableProperty] public partial bool Loop { get; set; } = true;
        [ObservableProperty] public partial bool Floor { get; set; } = true;

        /// <summary>発生源を円で動かす(移動距離で生む spawner・煙の尾の確認用)。</summary>
        [ObservableProperty] public partial bool Move { get; set; }

        /// <summary>保存しなくても編集をプレビューへ映す(一時ファイルへ cook してランタイムへ登録し直す)。</summary>
        [ObservableProperty] public partial bool Live { get; set; } = true;

        /// <summary>シミュレーションを止める(描画は最後の状態のまま)。止めた瞬間の粒を読み戻す(属性スプレッドシート)。</summary>
        [ObservableProperty] public partial bool Paused { get; set; }

        /// <summary>属性スプレッドシート(粒ごとの属性の表)をプレビューの下に出す。出した時点の粒を読み戻す。</summary>
        [ObservableProperty] public partial bool ShowParticles { get; set; }

        [ObservableProperty] public partial string Status { get; set; } = "Waiting for the runtime…";
        [ObservableProperty] public partial string Time { get; set; } = string.Empty;

        public bool HasChannels => Channels.Count > 0;

        public uint RestartSeq => _restartSeq;

        /// <summary>粒の読み戻しの要求番号(進めるとランタイムが今の粒を返す)。</summary>
        public uint SnapshotSeq => _snapshotSeq;

        /// <summary>ランタイムから粒のスナップショットが届いた(UI スレッド)。</summary>
        public event Action<ZenEditor.Effect.Inspect.EffectParticleSnapshot>? SnapshotReceived;

        /// <summary>状態(restart / loop / floor)が変わった → ランタイムへ送る。</summary>
        public event Action? StateChanged;

        /// <summary>ライブの切り替え(on にした時点で今の中身を映す)。</summary>
        public event Action<bool>? LiveChanged;

        partial void OnLoopChanged(bool value) => StateChanged?.Invoke();
        partial void OnFloorChanged(bool value) => StateChanged?.Invoke();
        partial void OnMoveChanged(bool value) => StateChanged?.Invoke();
        partial void OnLiveChanged(bool value) => LiveChanged?.Invoke(value);

        partial void OnPausedChanged(bool value)
        {
            if (value)
            {
                _snapshotSeq++; // 止めた瞬間の粒を見る(止める要求と同じ状態の送信で読み戻す)
            }
            StateChanged?.Invoke();
        }

        partial void OnShowParticlesChanged(bool value)
        {
            if (value)
            {
                Capture();
            }
        }

        /// <summary>今の粒を読み戻す(止めていなくても、その瞬間の値)。</summary>
        [RelayCommand]
        private void Capture()
        {
            _snapshotSeq++;
            StateChanged?.Invoke();
        }

        /// <summary>ランタイムから届いた粒のスナップショット(UI スレッド)。</summary>
        public void ApplySnapshot(ZenEditor.Effect.Inspect.EffectParticleSnapshot snapshot) => SnapshotReceived?.Invoke(snapshot);

        [RelayCommand]
        private void Restart()
        {
            _restartSeq++;
            StateChanged?.Invoke();
        }

        /// <summary>行の並び(Part 名 / Channel 名 / Part ごとのメモリ)を資産に合わせる。検査のたびに呼ぶ。</summary>
        public void SetLayout(IReadOnlyList<string> partNames, IReadOnlyList<string> channelNames, IReadOnlyList<long>? partBytes)
        {
            if (!SameNames(Parts, partNames))
            {
                Parts.Clear();
                foreach (string name in partNames)
                {
                    Parts.Add(new EffectPartStatsRow(name));
                }
            }
            for (int i = 0; i < Parts.Count; i++)
            {
                Parts[i].Memory = partBytes != null && i < partBytes.Count ? FormatBytes(partBytes[i]) : string.Empty;
            }
            if (Channels.Count != channelNames.Count || !SameNames(Channels, channelNames))
            {
                Channels.Clear();
                foreach (string name in channelNames)
                {
                    Channels.Add(new EffectChannelStatsRow(name));
                }
                OnPropertyChanged(nameof(HasChannels));
            }
        }

        private static bool SameNames(IReadOnlyList<EffectPartStatsRow> rows, IReadOnlyList<string> names)
        {
            if (rows.Count != names.Count)
            {
                return false;
            }
            for (int i = 0; i < names.Count; i++)
            {
                if (rows[i].Name != names[i])
                {
                    return false;
                }
            }
            return true;
        }

        private static bool SameNames(IReadOnlyList<EffectChannelStatsRow> rows, IReadOnlyList<string> names)
        {
            for (int i = 0; i < names.Count; i++)
            {
                if (rows[i].Name != names[i])
                {
                    return false;
                }
            }
            return true;
        }

        /// <summary>ランタイムから届いた指標を反映する(UI スレッド)。Part / Channel の数が今の資産と違う間(cook 待ち)は数の合う分だけ。</summary>
        public void Apply(float time, uint restarts, IReadOnlyList<EffectPartStatsSample> parts, IReadOnlyList<EffectChannelStatsSample> channels)
        {
            Time = restarts > 0
                ? string.Create(CultureInfo.InvariantCulture, $"{time:0.0}s · restarted {restarts}×")
                : string.Create(CultureInfo.InvariantCulture, $"{time:0.0}s");
            Status = string.Empty;
            for (int i = 0; i < Parts.Count && i < parts.Count; i++)
            {
                EffectPartStatsSample s = parts[i];
                EffectPartStatsRow row = Parts[i];
                row.Alive = $"{s.Alive} / {s.Capacity}";
                row.Fill = s.Capacity == 0 ? 0.0 : Math.Clamp((double)s.Alive / s.Capacity, 0.0, 1.0);
                row.Spawned = $"{s.SpawnedPerSecond}/s";
                row.Peak = s.MaxAlive.ToString(CultureInfo.InvariantCulture);
                var problems = new List<string>();
                if (s.NanCount > 0)
                {
                    problems.Add($"{s.NanCount} NaN");
                }
                if (s.Capacity > 0 && s.MaxAlive >= s.Capacity)
                {
                    problems.Add("hit max particles");
                }
                if (s.OutOfBounds)
                {
                    problems.Add("outside bounds");
                }
                row.Problems = string.Join(" · ", problems);
                row.HasProblems = problems.Count > 0;
            }
            for (int i = 0; i < Channels.Count && i < channels.Count; i++)
            {
                EffectChannelStatsSample c = channels[i];
                EffectChannelStatsRow row = Channels[i];
                string text = $"{c.Written} written";
                if (c.Overflow > 0)
                {
                    text += $" · {c.Overflow} overflow";
                }
                if (c.DroppedByGeneration > 0)
                {
                    text += $" · {c.DroppedByGeneration} cut by generation";
                }
                row.Text = text;
                row.HasProblems = c.Overflow > 0;
            }
        }

        private static string FormatBytes(long bytes) => bytes switch
        {
            >= 1024 * 1024 => string.Create(CultureInfo.InvariantCulture, $"{bytes / (1024.0 * 1024.0):0.0} MB"),
            >= 1024 => string.Create(CultureInfo.InvariantCulture, $"{bytes / 1024.0:0} KB"),
            _ => $"{bytes} B",
        };
    }
}
