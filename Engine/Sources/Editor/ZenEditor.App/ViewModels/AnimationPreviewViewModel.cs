using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.UI;
using ZenEditor.Generated.Cpp;
using ZenEditor.Ipc;
using ZenEditor.Mathematics;
using ZenEditor.Mesh;
using ZenEditor.RuntimePreview;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// アニメプレビュー(Skeleton/AnimClip)のランタイム → エディタ便を **1 回だけ** 登録して
    /// 窓(VM)へ配る fan-out ハブ。RuntimeChannel.On は 1 型 1 ハンドラ(後勝ち)なので、
    /// 窓ごとの VM が直接 On すると先に開いた窓が黙る — 中央 1 登録 + sessionId フィルタは各 VM。
    /// イベントは UI スレッドへマーシャリング済み。
    /// </summary>
    public sealed class AnimationPreviewMessages
    {
        public event Action<AnimPreviewDocumentMsgReader>? DocumentReceived;
        public event Action<AnimPreviewTimeMsgReader>? TimeReceived;
        public event Action<AnimPreviewJointPickedMsgReader>? JointPicked;

        public AnimationPreviewMessages(RuntimeChannel channel)
        {
            channel.On<AnimPreviewDocumentMsgReader>(msg =>
                Dispatcher.UIThread.Post(() => DocumentReceived?.Invoke(msg)));
            channel.On<AnimPreviewTimeMsgReader>(msg =>
                Dispatcher.UIThread.Post(() => TimeReceived?.Invoke(msg)));
            channel.On<AnimPreviewJointPickedMsgReader>(msg =>
                Dispatcher.UIThread.Post(() => JointPicked?.Invoke(msg)));
        }
    }

    /// <summary>
    /// 読み取り専用 Transform 表示(位置/回転/拡縮)の値。TransformComponent の詳細パネルと同じ見た目
    /// (VectorBox 3 行・回転は ZXY オイラー度)にするための平坦なプロパティ束。値は bind pose か
    /// ランタイムの評価ポーズ(<see cref="AnimationPreviewViewModel"/> が差し替える)。
    /// </summary>
    public sealed partial class TransformDisplayViewModel : ObservableObject
    {
        private const double R2D = 180.0 / Math.PI;

        [ObservableProperty] public partial double TranslationX { get; set; }
        [ObservableProperty] public partial double TranslationY { get; set; }
        [ObservableProperty] public partial double TranslationZ { get; set; }
        /// <summary>回転(ZXY 外部回転のオイラー角・度。詳細パネルの Quaternion エディタと同じ写像)。</summary>
        [ObservableProperty] public partial double RotationX { get; set; }
        [ObservableProperty] public partial double RotationY { get; set; }
        [ObservableProperty] public partial double RotationZ { get; set; }
        [ObservableProperty] public partial double ScaleX { get; set; } = 1.0;
        [ObservableProperty] public partial double ScaleY { get; set; } = 1.0;
        [ObservableProperty] public partial double ScaleZ { get; set; } = 1.0;

        public void Set(in Vector3 translation, in Quaternion rotation, in Vector3 scale)
        {
            Vector3 euler = rotation.ToEulerZXYEx();
            TranslationX = translation.X;
            TranslationY = translation.Y;
            TranslationZ = translation.Z;
            RotationX = euler.X * R2D;
            RotationY = euler.Y * R2D;
            RotationZ = euler.Z * R2D;
            ScaleX = scale.X;
            ScaleY = scale.Y;
            ScaleZ = scale.Z;
        }

        public void Set(in Vector3 translation, in Quaternion rotation, float uniformScale) =>
            Set(translation, rotation, new Vector3(uniformScale, uniformScale, uniformScale));
    }

    /// <summary>joint ツリーの 1 ノード(document の joints から構築。読み取り専用)。</summary>
    public sealed partial class AnimJointNodeViewModel : ObservableObject
    {
        public required string Name { get; init; }
        public required ulong PathHash { get; init; }
        public required int Index { get; init; }
        public required string CanonicalPath { get; init; }
        public required int Depth { get; init; }
        public AnimJointNodeViewModel? Parent { get; init; }
        public Vector3 LocalTranslation { get; init; }
        public Quaternion LocalRotation { get; init; }
        public Vector3 LocalScale { get; init; }
        public Vector3 ModelTranslation { get; init; }
        public ObservableCollection<AnimJointNodeViewModel> Children { get; } = new();

        /// <summary>兄弟の末尾か(ガイド線の └ / ├ の判定。ツリー構築後の post-pass で確定)。</summary>
        public bool IsLastChild { get; set; }

        /// <summary>
        /// ガイド線(DCC 流のインデント縦線)の列ごとの「下へ続くか」。長さ = Depth。
        /// [k] = 深さ k+1 の祖先(末尾 = 自分)に後続の兄弟がいるか。描画は TreeGuideControl。
        /// </summary>
        public bool[] GuideContinues { get; set; } = Array.Empty<bool>();

        public bool HasChildren => Children.Count > 0;

        /// <summary>展開シェブロン(▸/▾。葉は空)。</summary>
        public string Chevron => Children.Count == 0 ? string.Empty : (IsExpanded ? "▾" : "▸");

        /// <summary>ゼブラ行背景(可視行の偶奇。RebuildVisibleRows が割り当てる)。</summary>
        [ObservableProperty]
        public partial Avalonia.Media.IBrush? RowBackground { get; set; }

        // model 合成(親→子 1 パス)の中間キャッシュ(表示には出さない)。
        public Quaternion LocalRotationModel { get; set; }
        public Vector3 LocalScaleModel { get; set; }

        // 詳細パネル用の表示文字列(XAML を StringFormat 地獄にしない)。Transform 値は
        // AnimationPreviewViewModel.LocalTransform / ModelTransform(VectorBox 読み取り専用表示)。
        public string PathHashText => $"0x{PathHash:X16}";

        /// <summary>クリップ表示中、この joint にトラックが結合できなかった(pathHash 不一致)。</summary>
        [ObservableProperty]
        public partial bool IsMissingTrack { get; set; }

        /// <summary>検索フィルタで可視か(自身 or 子孫が一致)。</summary>
        [ObservableProperty]
        public partial bool IsVisible { get; set; } = true;

        [ObservableProperty]
        public partial bool IsExpanded { get; set; } = true;

        /// <summary>展開状態の変化通知(TreeView 側のトグル → VM のゼブラ再計算)。VM が構築時に結ぶ。</summary>
        internal Action? ExpansionChanged { get; set; }

        partial void OnIsExpandedChanged(bool value)
        {
            OnPropertyChanged(nameof(Chevron));
            ExpansionChanged?.Invoke();
        }
    }

    /// <summary>
    /// ClipMarker 1 個のタイムライン表示(名前はランタイムに無い=hash 表示。将来: 名前テーブル)。
    /// </summary>
    public sealed record AnimMarkerViewModel(ulong MarkerHash, float Time, float Duration)
    {
        /// <summary>タイムライン上の位置(0..1)。</summary>
        public double Fraction => Duration > 0.0f ? Time / Duration : 0.0;

        public string Tooltip => $"{Time:F3}s — 0x{MarkerHash:X16}";
    }

    /// <summary>
    /// アニメプレビューウィンドウ(Skeleton 'SKEL' / AnimClip 'ANIM')**1 枚ぶん**の VM。
    /// アセットは read-only product(Save/dirty なし)。表示素材(joint 木・bind TRS・クリップ情報・
    /// 結合診断)は AnimPreviewDocumentMsg がランタイムから運ぶ(C# 側アセットは Name しか持たない)。
    ///  - Open の後に SetAnimPreviewContext(skeleton+clip の解決済みの組)を送る(SessionOpenSent 契機)
    ///  - 再生状態は SetAnimPreviewState の宣言的全量(再接続時も同じものを再送するだけ)
    /// </summary>
    public sealed partial class AnimationPreviewViewModel : ObservableObject, IEditorTabDocument
    {
        private static readonly AssetTypeId SkeletonTypeId = AssetTypeId.Of(typeof(SkeletonAsset));
        private static readonly AssetTypeId AnimClipTypeId = AssetTypeId.Of(typeof(AnimClipAsset));

        private readonly RuntimeChannel _channel;
        private readonly IAssetRegistry _registry;
        private readonly AnimationPreviewResolver _resolver;
        private readonly AssetPreviewService _preview;
        private readonly AnimationPreviewMessages _messages;
        private readonly ZenEditor.Core.Sync.SceneSyncService _sync; // skeleton のパス登録(Open は clip しか登録しない)

        private AssetId _skeletonId;
        private AssetId _clipId;
        private AssetId _skinnedMeshId; // 見た目メッシュ(同一 FBX 由来の候補。無効 = ボーンのみ)
        private uint _seekSeq;
        private bool _suppressStateSend; // document 反映等の内部更新で状態送信をループさせない

        public ulong SessionId { get; set; }

        public ExternalHwndHost? Host { get; private set; }

        public AnimationPreviewViewModel(RuntimeChannel channel, IAssetRegistry registry,
            AnimationPreviewResolver resolver, AssetPreviewService preview, AnimationPreviewMessages messages,
            ZenEditor.Core.Sync.SceneSyncService sync)
        {
            _channel = channel;
            _registry = registry;
            _resolver = resolver;
            _preview = preview;
            _messages = messages;
            _sync = sync;

            _preview.SessionOpenSent += OnSessionOpenSent;
            _messages.DocumentReceived += OnDocument;
            _messages.TimeReceived += OnTime;
            _messages.JointPicked += OnJointPicked;
            _channel.RuntimeConnected += OnRuntimeConnected;
        }

        // ===== タブ契約(IEditorTabDocument)=====

        public string TabTitle => string.IsNullOrEmpty(AssetTitle)
            ? (IsClip ? "Anim Preview" : "Skeleton")
            : AssetTitle; // タブ名はアセット名のみ

        System.Collections.IEnumerable? IEditorTabDocument.TabMenuItems => null;

        void IEditorTabDocument.OnTabClosed() => Detach();

        /// <summary>窓クローズ時のクリーンアップ(購読解除=リーク防止)。</summary>
        public void Detach()
        {
            _preview.SessionOpenSent -= OnSessionOpenSent;
            _messages.DocumentReceived -= OnDocument;
            _messages.TimeReceived -= OnTime;
            _messages.JointPicked -= OnJointPicked;
            _channel.RuntimeConnected -= OnRuntimeConnected;
        }

        // ===== 表示状態 =====

        [ObservableProperty]
        public partial bool IsPlaceholderVisible { get; set; } = true;

        [ObservableProperty]
        public partial string PlaceholderText { get; set; } = "プレビュー起動中…";

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        /// <summary>開いたアセット(SKEL or ANIM)の id(シェルフの Browse 用)。</summary>
        [ObservableProperty]
        public partial AssetId AssetId { get; set; }

        /// <summary>AnimClip ビューアか(false = Skeleton ビューア)。</summary>
        [ObservableProperty]
        public partial bool IsClip { get; set; }

        /// <summary>状態表示(Skeleton 未解決・ロード中等)。空 = 非表示。</summary>
        [ObservableProperty]
        public partial string StatusText { get; set; } = string.Empty;

        /// <summary>結合診断(クリップの matched/missing)。目立たせる場所(パネル上部)に出す。</summary>
        [ObservableProperty]
        public partial string DiagnosticsText { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool HasMissingTracks { get; set; }

        // 診断バナーの配色(欠けあり=警告/全結合=控えめな成功)。View は文字列バインドのみ。
        public Avalonia.Media.IBrush DiagnosticsForeground => HasMissingTracks
            ? Avalonia.Media.Brushes.Orange
            : new Avalonia.Media.SolidColorBrush(Avalonia.Media.Color.Parse("#9FCF9A"));
        public Avalonia.Media.IBrush DiagnosticsBackground => HasMissingTracks
            ? new Avalonia.Media.SolidColorBrush(Avalonia.Media.Color.Parse("#4A2E1E"))
            : new Avalonia.Media.SolidColorBrush(Avalonia.Media.Color.Parse("#22321E"));

        partial void OnHasMissingTracksChanged(bool value)
        {
            OnPropertyChanged(nameof(DiagnosticsForeground));
            OnPropertyChanged(nameof(DiagnosticsBackground));
        }

        // ===== joint ツリー =====

        public ObservableCollection<AnimJointNodeViewModel> RootJoints { get; } = new();

        private static readonly Avalonia.Media.IBrush OddRowBrush =
            new Avalonia.Media.SolidColorBrush(Avalonia.Media.Color.Parse("#1F2327"));

        private readonly List<AnimJointNodeViewModel> _flatJoints = new(); // index 順(親→子)

        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        [ObservableProperty]
        public partial AnimJointNodeViewModel? SelectedJoint { get; set; }

        [ObservableProperty]
        public partial string JointCountText { get; set; } = string.Empty;

        partial void OnSearchTextChanged(string value) => ApplySearchFilter();

        /// <summary>選択 joint の Transform(親空間)。bind pose で種を蒔き、ランタイムの評価ポーズで上書き。</summary>
        public TransformDisplayViewModel LocalTransform { get; } = new();

        /// <summary>選択 joint の Transform(骨格ルート空間)。</summary>
        public TransformDisplayViewModel ModelTransform { get; } = new();

        /// <summary>Transform 値の由来("bind" = バインドポーズ / "pose" = ランタイム評価。再生中はリアルタイム)。</summary>
        [ObservableProperty]
        public partial string TransformSourceText { get; set; } = "bind";

        partial void OnSelectedJointChanged(AnimJointNodeViewModel? value)
        {
            if (value != null)
            {
                // ランタイムのポーズ便(AnimPreviewTimeMsg)が届くまでは bind pose を見せる。
                // 選択変化はランタイム側で時刻便を dirty にするので、停止中でも 1 便で pose に置き換わる。
                LocalTransform.Set(value.LocalTranslation, value.LocalRotation, value.LocalScale);
                ModelTransform.Set(value.ModelTranslation, value.LocalRotationModel, value.LocalScaleModel);
                TransformSourceText = "bind";
            }
            SendPlaybackState(); // selectedJointPathHash 込みの全量(ビューポートのハイライト)
        }

        // ===== 再生状態(Phase 2 のタイムライン UI が操作する。Skeleton ビューアでは未使用)=====

        [ObservableProperty]
        public partial bool IsPlaying { get; set; }

        [ObservableProperty]
        public partial bool IsLooping { get; set; } = true;

        [ObservableProperty]
        public partial float PlaybackRate { get; set; } = 1.0f;

        /// <summary>表示用の現在時刻(権威=ランタイムの AnimPreviewTimeMsg)。</summary>
        [ObservableProperty]
        public partial float CurrentTime { get; set; }

        [ObservableProperty]
        public partial float Duration { get; set; }

        [ObservableProperty]
        public partial float FrameRate { get; set; }

        [ObservableProperty]
        public partial uint FrameCount { get; set; }

        /// <summary>ClipMarker のタイムライン tick(時刻+hash 表示)。</summary>
        public ObservableCollection<AnimMarkerViewModel> Markers { get; } = new();

        /// <summary>時刻/フレーム表示("1.234 / 5.000 s ・ frame 37/150")。</summary>
        public string TimeText => Duration <= 0.0f
            ? string.Empty
            : $"{CurrentTime:F3} / {Duration:F3} s ・ frame {(FrameRate > 0 ? (int)MathF.Round(CurrentTime * FrameRate) : 0)}/{(FrameCount > 0 ? FrameCount - 1 : 0)}";

        /// <summary>再生レート候補(ComboBox)。</summary>
        public IReadOnlyList<float> PlaybackRates { get; } = new[] { 0.1f, 0.25f, 0.5f, 1.0f, 1.5f, 2.0f };

        /// <summary>再生ヘッド(フレーム番号)。TransportBar と双方向 — 書き込みはフレームスナップのシーク。</summary>
        public long PlayheadFrame
        {
            get => FrameRate > 0 ? (long)MathF.Round(CurrentTime * FrameRate) : 0;
            set
            {
                if (FrameRate <= 0.0f || value == PlayheadFrame) { return; }
                IsPlaying = false;
                Seek(Math.Clamp(value / FrameRate, 0.0f, Duration));
            }
        }

        /// <summary>最終フレーム番号(TransportBar の範囲上限)。</summary>
        public long LastFrame => FrameCount > 0 ? FrameCount - 1 : 0;

        partial void OnIsPlayingChanged(bool value)
        {
            // 末尾で止まっている非ループ再生を再開するときは先頭へ(ボタン/バインドどちらからでも同じ)。
            if (value && !IsLooping && Duration > 0.0f && CurrentTime >= Duration)
            {
                Seek(0.0f);
            }
            SendPlaybackState();
        }

        partial void OnFrameCountChanged(uint value) => OnPropertyChanged(nameof(LastFrame));

        partial void OnIsLoopingChanged(bool value) => SendPlaybackState();
        partial void OnPlaybackRateChanged(float value) => SendPlaybackState();
        partial void OnCurrentTimeChanged(float value)
        {
            OnPropertyChanged(nameof(TimeText));
            OnPropertyChanged(nameof(PlayheadFrame));
        }
        partial void OnDurationChanged(float value) => OnPropertyChanged(nameof(TimeText));

        [RelayCommand]
        private void TogglePlay()
        {
            // 末端で停止した後の ▶ は先頭から(非ループ再生の自然な再開)。
            if (!IsPlaying && !IsLooping && Duration > 0.0f && CurrentTime >= Duration)
            {
                Seek(0.0f);
            }
            IsPlaying = !IsPlaying;
        }

        [RelayCommand]
        private void StepForward() => StepFrames(+1);

        [RelayCommand]
        private void StepBack() => StepFrames(-1);

        private void StepFrames(int delta)
        {
            if (FrameRate <= 0.0f)
            {
                return;
            }
            IsPlaying = false;
            float step = 1.0f / FrameRate;
            float snapped = MathF.Round(CurrentTime / step) * step;
            Seek(Math.Clamp(snapped + delta * step, 0.0f, Duration));
        }

        /// <summary>スクラブ(絶対時刻シーク)。seekSeq を進めて送る=状態再送では巻き戻らない。</summary>
        public void Seek(float timeSeconds)
        {
            _suppressStateSend = true;
            try
            {
                CurrentTime = timeSeconds;
            }
            finally
            {
                _suppressStateSend = false;
            }
            ++_seekSeq;
            SendPlaybackState();
        }

        // ===== 入口(合成ルートの WindowFactory が呼ぶ)=====

        /// <summary>この窓に表示するアセットを設定する(fourCC で SKEL/ANIM を判別)。</summary>
        public void ShowAsset(AssetId assetId, AssetTypeId assetTypeId)
        {
            AssetId = assetId;
            IsClip = assetTypeId == AnimClipTypeId;
            AssetTitle = _registry.TryGetAsset(assetId, out AssetRecord record)
                ? Path.GetFileNameWithoutExtension(record.Path)
                : string.Empty;
            OnPropertyChanged(nameof(TabTitle));

            if (IsClip)
            {
                _clipId = assetId;
                // 骨格 = AnimClipAsset.Skeleton(取り込み時に確定)。参照が無い旧 import は索引へ後退。
                _skeletonId = _resolver.ResolveSkeleton(assetId);
                StatusText = _skeletonId.IsValid
                    ? string.Empty
                    : "Skeleton を解決できません(このクリップの由来 FBX を再インポートすると関連付きます)";
                // 見た目メッシュ = SkeletonAsset.PreviewMesh(→索引候補)。無効 = ボーンのみ。
                _skinnedMeshId = _resolver.ResolvePreviewMesh(_skeletonId);
            }
            else
            {
                _skeletonId = assetId;
                _clipId = default;
                _skinnedMeshId = default;
                StatusText = string.Empty;
            }
        }

        public void AttachHost(ExternalHwndHost host)
        {
            Host = host;
            host.StateChanged += () =>
            {
                IsPlaceholderVisible = !host.IsEmbedded;
                if (!host.IsEmbedded)
                {
                    PlaceholderText = "プレビュー起動中…";
                }
            };
        }

        // ===== IPC(コンテキスト/状態の送信・document/time の受信)=====

        private void OnSessionOpenSent(ulong sessionId)
        {
            if (sessionId == SessionId)
            {
                SendContext();
            }
        }

        private void OnRuntimeConnected()
        {
            // 再接続時は Open がサービス側で再送されるが、コンテキスト/状態は自分の責務で再送する
            // (宣言的メッセージなので同じものを送るだけ)。Open より先着しても runtime 側で破棄される
            // だけなので、確実な契機(SessionOpenSent)が本線・これは保険。
            Dispatcher.UIThread.Post(() =>
            {
                SendContext();
                SendPlaybackState();
            });
        }

        private void SendContext()
        {
            if (!_skeletonId.IsValid)
            {
                return; // AnimClip で Skeleton 未解決(StatusText 表示済み)
            }
            // Skeleton のパス登録は自分の責務: Open が登録するのは開いたアセット(ANIM なら clip)だけで、
            // clip product は skeleton 参照を持たない(ImportMap 空)ため依存連鎖でも登録されない。
            // 未登録のままだとランタイムの controller が永遠に解決待ちになる。冪等(dedupe)なので毎回呼ぶ。
            _sync.EnsureAssetPathRegistered(_skeletonId);
            if (_skinnedMeshId.IsValid)
            {
                // 見た目メッシュのパス登録(cook-on-resolve+マテリアル等の依存連鎖は SceneSync が面倒を見る)。
                _sync.EnsureAssetPathRegistered(_skinnedMeshId);
            }
            _ = _channel.SendSetAnimPreviewContextAsync(SessionId, requestId: 1, _skeletonId, _clipId,
                _skinnedMeshId);
            SendPlaybackState();
        }

        private void SendPlaybackState()
        {
            if (_suppressStateSend || !_skeletonId.IsValid)
            {
                return;
            }
            _ = _channel.SendSetAnimPreviewStateAsync(SessionId, IsPlaying, IsLooping, PlaybackRate,
                CurrentTime, _seekSeq, SelectedJoint?.PathHash ?? 0);
        }

        private void OnDocument(AnimPreviewDocumentMsgReader document)
        {
            if (document.SessionId != SessionId)
            {
                return;
            }
            _suppressStateSend = true;
            try
            {
                BuildJointTree(document);
                Duration = document.Duration;
                FrameRate = document.FrameRate;
                FrameCount = document.FrameCount;
                Markers.Clear();
                foreach (AnimPreviewMarkerItem marker in document.Markers)
                {
                    Markers.Add(new AnimMarkerViewModel(marker.MarkerHash, marker.Time, document.Duration));
                }
                if (document.HasClip != 0)
                {
                    uint missing = document.TrackCount - document.MatchedTrackCount;
                    HasMissingTracks = missing > 0;
                    DiagnosticsText = missing == 0
                        ? $"トラック {document.MatchedTrackCount}/{document.TrackCount} 結合"
                        : $"トラック {document.MatchedTrackCount}/{document.TrackCount} 結合 — {missing} 本が骨格に見つかりません";
                    StatusText = string.Empty;
                }
                else
                {
                    HasMissingTracks = false;
                    DiagnosticsText = string.Empty;
                }
                JointCountText = $"{document.Joints.Length} joints";
            }
            finally
            {
                _suppressStateSend = false;
            }
        }

        /// <summary>ビューポートクリックのボーン選択をツリーへ反映(0 = 空クリック=解除)。</summary>
        private void OnJointPicked(AnimPreviewJointPickedMsgReader picked)
        {
            if (picked.SessionId != SessionId)
            {
                return;
            }
            if (picked.JointPathHash == 0)
            {
                SelectedJoint = null; // 状態エコーバック(selected=0)がランタイム側の解除も確定する
                return;
            }
            AnimJointNodeViewModel? node = _flatJoints.FirstOrDefault(j => j.PathHash == picked.JointPathHash);
            if (node == null)
            {
                return;
            }
            // 折りたたみ内のノードでも TreeView 選択が見えるよう祖先を展開してから選択する。
            for (AnimJointNodeViewModel? ancestor = node.Parent; ancestor != null; ancestor = ancestor.Parent)
            {
                ancestor.IsExpanded = true;
            }
            SelectedJoint = node; // OnSelectedJointChanged が状態全量を送る=ランタイムのハイライト確定
        }

        private void OnTime(AnimPreviewTimeMsgReader time)
        {
            if (time.SessionId != SessionId)
            {
                return;
            }
            // 権威時刻の反映(内部更新=状態送信ループさせない)。
            _suppressStateSend = true;
            try
            {
                CurrentTime = time.Time;
                IsPlaying = time.Playing != 0;
            }
            finally
            {
                _suppressStateSend = false;
            }
            // 選択 joint の評価ポーズ(同便)。選択が入れ替わった直後の古い便は hash 不一致で捨てる。
            AnimJointNodeViewModel? selected = SelectedJoint;
            if (selected != null && time.SelectedJointPathHash != 0
                && time.SelectedJointPathHash == selected.PathHash)
            {
                LocalTransform.Set(
                    new Vector3(time.LocalTranslationX, time.LocalTranslationY, time.LocalTranslationZ),
                    new Quaternion(time.LocalRotationX, time.LocalRotationY, time.LocalRotationZ, time.LocalRotationW),
                    time.LocalScale);
                ModelTransform.Set(
                    new Vector3(time.ModelTranslationX, time.ModelTranslationY, time.ModelTranslationZ),
                    new Quaternion(time.ModelRotationX, time.ModelRotationY, time.ModelRotationZ, time.ModelRotationW),
                    time.ModelScale);
                TransformSourceText = "pose";
            }
        }

        // ===== joint ツリー構築(document の親→子順フラット配列 → ツリー)=====

        private void BuildJointTree(AnimPreviewDocumentMsgReader document)
        {
            RootJoints.Clear();
            _flatJoints.Clear();
            SelectedJoint = null;

            string[] names = string.IsNullOrEmpty(document.JointNames)
                ? Array.Empty<string>()
                : document.JointNames.Split('\n');
            var missing = new HashSet<ulong>(document.MissingTrackHashes);

            for (int i = 0; i < document.Joints.Length; ++i)
            {
                AnimPreviewJointItem joint = document.Joints[i];
                string name = i < names.Length && names[i].Length > 0 ? names[i] : $"joint_{i}";
                AnimJointNodeViewModel? parent = joint.ParentIndex >= 0 && joint.ParentIndex < _flatJoints.Count
                    ? _flatJoints[joint.ParentIndex]
                    : null;

                var localTranslation = new Vector3(joint.TranslationX, joint.TranslationY, joint.TranslationZ);
                var localRotation = new Quaternion(joint.RotationX, joint.RotationY, joint.RotationZ, joint.RotationW);
                var localScale = new Vector3(joint.ScaleX, joint.ScaleY, joint.ScaleZ);
                // model 位置(親→子 1 パス合成。scale は成分ごと=シアー無し前提のバインドポーズ表示用)。
                Vector3 modelTranslation = parent == null
                    ? localTranslation
                    : parent.ModelTranslation + RotateVector(parent.LocalRotationModel,
                        new Vector3(localTranslation.X * parent.LocalScaleModel.X,
                            localTranslation.Y * parent.LocalScaleModel.Y,
                            localTranslation.Z * parent.LocalScaleModel.Z));

                var node = new AnimJointNodeViewModel
                {
                    Name = name,
                    PathHash = joint.PathHash,
                    Index = i,
                    Depth = parent == null ? 0 : parent.Depth + 1,
                    Parent = parent,
                    CanonicalPath = parent == null ? name : parent.CanonicalPath + "/" + name,
                    LocalTranslation = localTranslation,
                    LocalRotation = localRotation,
                    LocalScale = localScale,
                    ModelTranslation = modelTranslation,
                    IsMissingTrack = false,
                };
                // model 合成用のキャッシュ(表示には出さない)。
                node.LocalRotationModel = parent == null
                    ? localRotation
                    : MultiplyQuaternion(parent.LocalRotationModel, localRotation);
                node.LocalScaleModel = parent == null
                    ? localScale
                    : new Vector3(parent.LocalScaleModel.X * localScale.X,
                        parent.LocalScaleModel.Y * localScale.Y,
                        parent.LocalScaleModel.Z * localScale.Z);

                // TreeView 側のトグル(IsExpanded TwoWay)でゼブラの可視順が変わるため通知を結ぶ。
                node.ExpansionChanged = RecomputeRowStripes;

                _flatJoints.Add(node);
                if (parent == null)
                {
                    RootJoints.Add(node);
                }
                else
                {
                    parent.Children.Add(node);
                }
            }

            // 欠けトラックの印: missing の pathHash は「クリップ側にしか無い」ハッシュなので joint には
            // 付かないが、逆に「クリップにトラックが無い joint」はここでは判定できない(track 一覧が
            // 要る)。診断バナー(DiagnosticsText)が本線で、ツリー印は将来拡張。
            _ = missing;

            // ガイド線の post-pass: IsLastChild と GuideContinues(child = parent の列 + 自分の続き)。
            AssignGuides(RootJoints, Array.Empty<bool>());

            ApplySearchFilter();
        }

        private static void AssignGuides(IReadOnlyList<AnimJointNodeViewModel> siblings, bool[] parentGuide)
        {
            for (int i = 0; i < siblings.Count; ++i)
            {
                AnimJointNodeViewModel node = siblings[i];
                node.IsLastChild = i == siblings.Count - 1;
                // 不変量: GuideContinues.Length == Depth([k] = 深さ k+1 の祖先に後続兄弟がいるか。
                // 末尾 = 自分)。ルートは列を持たない=空 — ここに自分のエントリを足すと全体が
                // 1 列ずれて、子側の行で祖先の継続縦線が消える。
                bool[] guide;
                if (node.Depth == 0)
                {
                    guide = Array.Empty<bool>();
                }
                else
                {
                    guide = new bool[parentGuide.Length + 1];
                    parentGuide.CopyTo(guide, 0);
                    guide[^1] = !node.IsLastChild;
                }
                node.GuideContinues = guide;
                AssignGuides(node.Children, guide);
            }
        }

        /// <summary>
        /// ゼブラ行背景の再計算(Outliner 流)。「見えている行」の偶奇なので、展開/折りたたみ・
        /// フィルタのたびに可視順を数え直す(表示は TreeView のまま=フラット化はしない)。
        /// </summary>
        private void RecomputeRowStripes()
        {
            int row = 0;
            void Walk(IReadOnlyList<AnimJointNodeViewModel> siblings)
            {
                foreach (AnimJointNodeViewModel node in siblings)
                {
                    if (!node.IsVisible)
                    {
                        continue;
                    }
                    // 偶数行も null でなく Transparent ブラシ: null 背景はヒットテスト素通しになり、
                    // 行の空白部分でクリック/ホバーが効かなくなる(名前の上だけ反応する)。
                    node.RowBackground = (row++ & 1) == 1 ? OddRowBrush : Avalonia.Media.Brushes.Transparent;
                    if (node.IsExpanded)
                    {
                        Walk(node.Children);
                    }
                }
            }
            Walk(RootJoints);
        }

        private void ApplySearchFilter()
        {
            string query = SearchText.Trim();
            bool all = query.Length == 0;
            // 葉→根の順(_flatJoints は親→子順なので逆順走査)で「自身一致 or 可視の子を持つ」を伝播。
            for (int i = _flatJoints.Count - 1; i >= 0; --i)
            {
                AnimJointNodeViewModel node = _flatJoints[i];
                bool selfMatch = all || node.Name.Contains(query, StringComparison.OrdinalIgnoreCase);
                bool childVisible = node.Children.Any(c => c.IsVisible);
                node.IsVisible = selfMatch || childVisible;
                if (!all && childVisible)
                {
                    node.IsExpanded = true; // 一致箇所まで自動展開
                }
            }
            RecomputeRowStripes();
        }

        // ===== 最小クォータニオン演算(表示用の model 合成。ライブラリ API 差異に依存しない)=====

        private static Quaternion MultiplyQuaternion(in Quaternion a, in Quaternion b) => new(
            a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
            a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
            a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W,
            a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z);

        private static Vector3 RotateVector(in Quaternion q, in Vector3 v)
        {
            // v' = v + 2w(u×v) + 2(u×(u×v))(u = (X,Y,Z))
            float ux = q.Y * v.Z - q.Z * v.Y;
            float uy = q.Z * v.X - q.X * v.Z;
            float uz = q.X * v.Y - q.Y * v.X;
            float uux = q.Y * uz - q.Z * uy;
            float uuy = q.Z * ux - q.X * uz;
            float uuz = q.X * uy - q.Y * ux;
            return new Vector3(
                v.X + 2.0f * (q.W * ux + uux),
                v.Y + 2.0f * (q.W * uy + uuy),
                v.Z + 2.0f * (q.W * uz + uuz));
        }
    }
}
