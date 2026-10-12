using System.Collections.Immutable;
using System.ComponentModel.DataAnnotations;
using System.Numerics;
using Xunit;
using ZenManaged.Testing;

namespace ZenManaged.Tests;

public enum SubtitleSize
{
    Small,
    Medium,
    Large,
}

public sealed record AccessibilitySettings : UserSettingsSection
{
    /// 字幕を表示する
    public bool Subtitles { get; init; } = true;

    /// 文字の大きさの倍率
    [Range(0.5, 2.0)]
    public float TextScale { get; init; } = 1.0f;

    public SubtitleSize Size { get; init; } = SubtitleSize.Medium;

    [FormerName("Caption")]
    public string Language { get; init; } = "ja";
}

public sealed record KeyBinding
{
    public string Action { get; init; } = "";

    public string Key { get; init; } = "";
}

public sealed record ControlsSettings : UserSettingsSection
{
    public ImmutableArray<KeyBinding> Bindings { get; init; } = ImmutableArray.Create(new KeyBinding { Action = "Jump", Key = "Space" });

    [Range(0.1, 10.0)]
    public double Sensitivity { get; init; } = 1.0;

    public ImmutableArray<int> Slots { get; init; } = ImmutableArray.Create(1, 2);

    public Vector2 Offset { get; init; }

    public TimeSpan HoldTime { get; init; } = TimeSpan.FromSeconds(0.5);
}

[FormerName("Old.Namespace.LegacyAudioSettings")]
public sealed record SoundSettings : UserSettingsSection
{
    [Range(0.0, 1.0)]
    public float Volume { get; init; } = 1.0f;
}

/// <summary>ユーザー設定の契約(Docs/Design/UserSettings.md §3.2)。</summary>
public sealed class UserSettingsTests : IDisposable
{
    public UserSettingsTests() => UserSettingsTestHost.Reset();

    public void Dispose() => UserSettingsTestHost.Reset();

    // ===== Get =====

    [Fact]
    public void Get_ReturnsDefaults_AndSameInstanceUntilChanged()
    {
        AccessibilitySettings first = UserSettings.Get<AccessibilitySettings>();
        Assert.True(first.Subtitles);
        Assert.Equal(1.0f, first.TextScale);
        Assert.Same(first, UserSettings.Get<AccessibilitySettings>());
        UserSettings.Set(first with { TextScale = 1.5f });
        AccessibilitySettings second = UserSettings.Get<AccessibilitySettings>();
        Assert.NotSame(first, second);
        Assert.Equal(1.5f, second.TextScale); // Set の直後(同じフレーム)から新しい値
        Assert.Equal(1.0f, first.TextScale);  // 古いスナップショットは変わらない
    }

    // ===== Set の結果 =====

    [Fact]
    public void Set_Unchanged_DoesNothing()
    {
        AccessibilitySettings s = UserSettings.Get<AccessibilitySettings>();
        SetResult result = UserSettings.Set(s with { });
        Assert.Equal(SetOutcome.Unchanged, result.Outcome);
        Assert.False(UserSettingsTestHost.IsDirty);
        int calls = 0;
        using IDisposable _ = UserSettings.OnChange<AccessibilitySettings>(_ => calls++);
        UserSettingsTestHost.Frame();
        Assert.Equal(0, calls);
    }

    [Fact]
    public void Set_Rejected_KeepsWholeValue()
    {
        AccessibilitySettings s = UserSettings.Get<AccessibilitySettings>();
        SetResult range = UserSettings.Set(s with { TextScale = 3.0f, Subtitles = false });
        Assert.Equal(SetOutcome.Rejected, range.Outcome);
        Assert.Contains("TextScale", range.Reason);
        Assert.Same(s, UserSettings.Get<AccessibilitySettings>()); // 一部だけ当てない(Subtitles も変わらない)
        Assert.NotEmpty(UserSettingsTestHost.Errors);

        Assert.Equal(SetOutcome.Rejected, UserSettings.Set(s with { Size = (SubtitleSize)42 }).Outcome);
        Assert.Equal(SetOutcome.Rejected, UserSettings.Set(s with { Language = null! }).Outcome);
        Assert.Equal(SetOutcome.Rejected, UserSettings.Set(s with { TextScale = float.NaN }).Outcome);
    }

    [Fact]
    public void Set_Locked_WhenCVarFixedByCommandLine()
    {
        UserSettingsTestHost.Reset(applyToEngine: true);
        UserSettingsTestHost.LockedCVars.Add("r.RenderScale");
        GraphicsSettings g = UserSettings.Get<GraphicsSettings>();
        SetResult result = UserSettings.Set(g with { RenderScale = 0.75f });
        Assert.Equal(SetOutcome.Locked, result.Outcome);
        Assert.Contains("RenderScale", result.Reason);
        Assert.Equal(SetOutcome.Applied, UserSettings.Set(g with { Shadows = false }).Outcome); // 固定されていない項目は変えられる
    }

    [Fact]
    public void Set_WindowSizeAndMode_LockedWhenSetResFixedByCommandLine()
    {
        // r.SetRes(--cvars r.SetRes=1280x720)は自動検証が撮影寸法を固定する口。ユーザー設定の窓の大きさ・画面モードより強い。
        UserSettingsTestHost.Reset(applyToEngine: true);
        UserSettingsTestHost.LockedCVars.Add("r.SetRes");
        UserSettingsTestHost.MarkWindowCreated();
        DisplaySettings d = UserSettings.Get<DisplaySettings>();
        SetResult width = UserSettings.Set(d with { Width = 1920 });
        Assert.Equal(SetOutcome.Locked, width.Outcome);
        Assert.Contains("Width", width.Reason);
        Assert.Equal(SetOutcome.Locked, UserSettings.Set(d with { Height = 1080 }).Outcome);
        Assert.Equal(SetOutcome.Locked, UserSettings.Set(d with { Mode = WindowMode.Borderless }).Outcome);
        Assert.Equal(SetOutcome.Applied, UserSettings.Set(d with { VSync = !d.VSync }).Outcome); // 窓の大きさ以外は変えられる
        UserSettingsTestHost.Frame();
        Assert.Empty(UserSettingsTestHost.WindowChanges); // 固定中は窓を動かさない(VSync の反映でも)
    }

    [Fact]
    public void Set_WithExpected_ConflictsWhenChangedBySomeoneElse()
    {
        AccessibilitySettings opened = UserSettings.Get<AccessibilitySettings>();
        AccessibilitySettings edited = opened with { TextScale = 1.5f };
        UserSettings.Set(edited);                                        // 設定画面が変えた
        UserSettings.Set(edited with { Subtitles = false });             // 別の画面・Operations が変えた
        SetResult cancel = UserSettings.Set(opened, expected: edited);   // 画面のキャンセル
        Assert.Equal(SetOutcome.Conflict, cancel.Outcome);
        Assert.False(UserSettings.Get<AccessibilitySettings>().Subtitles); // 他人の変更を黙って戻さない

        AccessibilitySettings now = UserSettings.Get<AccessibilitySettings>();
        Assert.Equal(SetOutcome.Applied, UserSettings.Set(opened, expected: now).Outcome);
    }

    // ===== OnChange =====

    [Fact]
    public void OnChange_OncePerFrameWithLastValue_AppliersFirst_SubscribersInOrder()
    {
        UserSettingsTestHost.Reset(applyToEngine: true);
        var log = new List<string>();
        using IDisposable a = UserSettings.OnChange<GraphicsSettings>(g => log.Add($"a:{g.RenderScale}:{UserSettingsTestHost.CVars["r.RenderScale"]}"));
        using IDisposable b = UserSettings.OnChange<GraphicsSettings>(g => log.Add($"b:{g.RenderScale}"));
        GraphicsSettings g = UserSettings.Get<GraphicsSettings>();
        UserSettings.Set(g with { RenderScale = 0.9f });
        UserSettings.Set(g with { RenderScale = 0.8f });
        Assert.Empty(log); // 通知はフレームの頭
        UserSettingsTestHost.Frame();
        Assert.Equal(["a:0.8:0.8", "b:0.8"], log); // 反映役(CVar)が先・購読した順・最後の値で 1 回
        UserSettingsTestHost.Frame();
        Assert.Equal(2, log.Count);
    }

    [Fact]
    public void OnChange_SetInsideHandler_IsNotifiedNextFrame()
    {
        var values = new List<float>();
        using IDisposable _ = UserSettings.OnChange<AccessibilitySettings>(s =>
        {
            values.Add(s.TextScale);
            if (s.TextScale < 1.2f)
            {
                UserSettings.Set(s with { TextScale = 1.25f }); // 再入: 次のフレームへ
            }
        });
        UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { TextScale = 1.1f });
        UserSettingsTestHost.Frame();
        Assert.Equal([1.1f], values);
        Assert.Equal(1.25f, UserSettings.Get<AccessibilitySettings>().TextScale); // メモリの値は即時
        UserSettingsTestHost.Frame();
        Assert.Equal([1.1f, 1.25f], values);
    }

    [Fact]
    public void OnChange_HandlerException_IsLoggedAndOthersStillRun()
    {
        int later = 0;
        using IDisposable a = UserSettings.OnChange<AccessibilitySettings>(_ => throw new InvalidOperationException("boom"));
        using IDisposable b = UserSettings.OnChange<AccessibilitySettings>(_ => later++);
        UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { Subtitles = false });
        UserSettingsTestHost.Frame();
        Assert.Equal(1, later);
        Assert.Contains(UserSettingsTestHost.Errors, e => e.Contains("boom"));
    }

    [Fact]
    public void OnChange_DisposeStops_AndScopeEndDisposesAutomatically()
    {
        int direct = 0;
        int scoped = 0;
        IDisposable subscription = UserSettings.OnChange<AccessibilitySettings>(_ => direct++);
        TaskScope component = TaskScope.Root.CreateChild("Component");
        using (component.Activate())
        {
            _ = UserSettings.OnChange<AccessibilitySettings>(_ => scoped++); // 明示の破棄(スコープの終わりで外れることを確かめる)
        }
        subscription.Dispose();
        component.Cancel(); // スクリプトの取り外し
        UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { Subtitles = false });
        UserSettingsTestHost.Frame();
        Assert.Equal(0, direct);
        Assert.Equal(0, scoped);
    }

    // ===== 読み込み(寛容) =====

    [Fact]
    public void Load_IsLenient_ClampsAndDefaultsWithWarnings()
    {
        UserSettingsTestHost.Reset("""
            [Game.Accessibility]
            TextScale = 9.0
            Subtitles = "yes"
            Size = "Huge"
            """);
        AccessibilitySettings s = UserSettings.Get<AccessibilitySettings>();
        Assert.Equal(2.0f, s.TextScale); // 丸める
        Assert.True(s.Subtitles);         // 型違い → 既定値
        Assert.Equal(SubtitleSize.Medium, s.Size); // 知らない名前 → 既定値
        Assert.Equal(3, UserSettingsTestHost.Warnings.Count);
        UserSettingsTestHost.Flush();
        Assert.Contains("TextScale = 2.0", UserSettingsTestHost.StoredText); // 正規化して書き直す
        Assert.DoesNotContain("\"yes\"", UserSettingsTestHost.StoredText);
    }

    [Fact]
    public void Load_BrokenSyntax_BacksUpAndStartsWithDefaults()
    {
        UserSettingsTestHost.Reset("[Game.Accessibility\nTextScale = ");
        Assert.Equal(1.0f, UserSettings.Get<AccessibilitySettings>().TextScale);
        Assert.Equal("[Game.Accessibility\nTextScale = ", UserSettingsTestHost.BackupText);
        Assert.Contains(UserSettingsTestHost.Warnings, w => w.Contains("書式"));
    }

    [Fact]
    public void FormerNames_ForKeyAndSection_AreRead_AndWrittenWithNewNames()
    {
        UserSettingsTestHost.Reset("""
            [Game.Accessibility]
            Caption = "en"

            [Game.LegacyAudio]
            Volume = 0.25
            """);
        Assert.Equal("en", UserSettings.Get<AccessibilitySettings>().Language);
        Assert.Equal(0.25f, UserSettings.Get<SoundSettings>().Volume);
        UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { Subtitles = false }); // 保存のきっかけ
        UserSettingsTestHost.Flush();
        string text = UserSettingsTestHost.StoredText!;
        Assert.Contains("Language = \"en\"", text);
        Assert.DoesNotContain("Caption", text);
        Assert.Contains("[Game.Sound]", text);
        Assert.DoesNotContain("LegacyAudio", text);
    }

    // ===== 書き出し =====

    [Fact]
    public void Write_OnlyNonDefaults_DefaultsAsComments_UnknownKeysKept()
    {
        UserSettingsTestHost.Reset("""
            Future = 1

            [Game.Accessibility]
            FutureOption = "keep me"

            [Mods.Something]
            Enabled = true
            """);
        UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { TextScale = 1.5f });
        UserSettingsTestHost.Flush();
        string text = UserSettingsTestHost.StoredText!;
        Assert.Contains("TextScale = 1.5", text);
        Assert.Contains("# Subtitles = true  (既定。true / false)", text);
        Assert.Contains("# 字幕を表示する", text);                  // 説明は /// の行から
        Assert.Contains("FutureOption = \"keep me\"", text);         // 知らないキー
        Assert.Contains("[Mods.Something]", text);                  // 知らないセクション
        Assert.Contains("Future = 1", text);                        // 根の知らない値
        Assert.Contains("# Width = 1280  (既定。320 〜 16384)", text); // エンジンの設定も既定値はコメント

        // 書き戻したものを読み直しても同じ値
        UserSettingsTestHost.Reset(text);
        Assert.Equal(1.5f, UserSettings.Get<AccessibilitySettings>().TextScale);
    }

    [Fact]
    public void Write_ArraysRecordsVectorsTimeSpan_RoundTrip()
    {
        ControlsSettings c = UserSettings.Get<ControlsSettings>() with
        {
            Bindings = [new KeyBinding { Action = "Jump", Key = "Space" }, new KeyBinding { Action = "Dash", Key = "Shift" }],
            Slots = [3, 4, 5],
            Offset = new Vector2(0.5f, -1.0f),
            HoldTime = TimeSpan.FromSeconds(1.25),
            Sensitivity = 2.5,
        };
        Assert.Equal(SetOutcome.Applied, UserSettings.Set(c).Outcome);
        UserSettingsTestHost.Flush();
        string text = UserSettingsTestHost.StoredText!;
        UserSettingsTestHost.Reset(text);
        ControlsSettings loaded = UserSettings.Get<ControlsSettings>();
        Assert.Equal(c.Bindings.AsEnumerable(), loaded.Bindings.AsEnumerable());
        Assert.Equal(c.Slots.AsEnumerable(), loaded.Slots.AsEnumerable());
        // 中身が同じなら、別に作った配列でも同じ値として扱う(Unchanged・期待値付き Set)
        Assert.Equal(SetOutcome.Unchanged, UserSettings.Set(loaded with { Slots = [3, 4, 5] }).Outcome);
        Assert.Equal(SetOutcome.Applied, UserSettings.Set(loaded with { Sensitivity = 3.0 }, expected: c).Outcome);
        Assert.Equal(c.Offset, loaded.Offset);
        Assert.Equal(c.HoldTime, loaded.HoldTime);
        Assert.Equal(c.Sensitivity, loaded.Sensitivity);
        Assert.Empty(UserSettingsTestHost.Warnings);
    }

    // ===== 保存 =====

    [Fact]
    public void Save_IsDeferred_AndFailureKeepsMemoryValue()
    {
        UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { TextScale = 1.5f });
        UserSettingsTestHost.Frame();
        Assert.Null(UserSettingsTestHost.StoredText); // 1 秒待つ(まとめる)
        UserSettingsTestHost.FailWrites = true;
        UserSettingsTestHost.Flush();
        Assert.Contains(UserSettingsTestHost.Errors, e => e.Contains("保存できません"));
        Assert.Equal(1.5f, UserSettings.Get<AccessibilitySettings>().TextScale);
        Assert.True(UserSettingsTestHost.IsDirty);   // 次の機会に再試行
        UserSettingsTestHost.FailWrites = false;
        UserSettingsTestHost.Flush();
        Assert.Contains("TextScale = 1.5", UserSettingsTestHost.StoredText);
    }

    // ===== エンジンの設定 =====

    [Fact]
    public void EngineSettings_AppliedToCVars_OnlyWhenAllowed()
    {
        UserSettingsTestHost.Reset("[Graphics]\nRenderScale = 0.75\nAntiAliasing = \"Fxaa\"\n[Display]\nFrameRateLimit = 60\n", applyToEngine: true);
        Assert.Equal("0.75", UserSettingsTestHost.CVars["r.RenderScale"]);
        Assert.Equal("2", UserSettingsTestHost.CVars["r.AA"]);
        Assert.Equal("60", UserSettingsTestHost.CVars["r.MaxFPS"]);

        UserSettingsTestHost.Reset("[Graphics]\nRenderScale = 0.75\n", applyToEngine: false); // エディタに埋め込み・ヘッドレス
        Assert.Empty(UserSettingsTestHost.CVars);
    }

    [Fact]
    public void DisplayChange_AfterWindowCreated_SwitchesWindow()
    {
        UserSettingsTestHost.Reset(applyToEngine: true);
        DisplaySettings d = UserSettings.Get<DisplaySettings>();
        UserSettings.Set(d with { Width = 1600, Height = 900 });
        UserSettingsTestHost.Frame();
        Assert.Empty(UserSettingsTestHost.WindowChanges); // 窓を作る前は起動時の作り方で渡す
        UserSettingsTestHost.MarkWindowCreated();
        UserSettings.Set(UserSettings.Get<DisplaySettings>() with { Mode = WindowMode.Borderless });
        UserSettingsTestHost.Frame();
        Assert.Equal([(WindowMode.Borderless, 1600, 900)], UserSettingsTestHost.WindowChanges);
    }

    // ===== スレッド =====

    [Fact]
    public void Set_FromOtherThread_Throws()
    {
        Exception? caught = null;
        var thread = new Thread(() =>
        {
            try { UserSettings.Set(UserSettings.Get<AccessibilitySettings>() with { Subtitles = false }); }
            catch (Exception e) { caught = e; }
        });
        thread.Start();
        thread.Join();
        Assert.IsType<InvalidOperationException>(caught);
    }
}
