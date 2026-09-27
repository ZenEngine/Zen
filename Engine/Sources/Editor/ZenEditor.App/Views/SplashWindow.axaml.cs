using System;
using Avalonia.Controls;
using Avalonia.Interactivity;
using Avalonia.Markup.Xaml;

namespace ZenEditor.App.Views;

public partial class SplashWindow : Window
{
    public SplashWindow()
    {
        AvaloniaXamlLoader.Load(this);
        this.FindControl<TextBlock>("VersionLabel")!.Text = $"V {EditorVersionInfo.EditorVersion}";
    }

    public void SetStage(int stage, string message)
    {
        this.FindControl<TextBlock>("StatusLabel")!.Text = message;
        this.FindControl<TextBlock>("StageLabel")!.Text = $"{stage:00} / 06";
        this.FindControl<ProgressBar>("StartupProgress")!.Value = stage;
    }

    public void ShowFailure(Exception error)
    {
        Title = "Zen — Startup failed";
        var status = this.FindControl<TextBlock>("StatusLabel")!;
        status.Text = "Startup failed. " + error.Message;
        ToolTip.SetTip(status, error.ToString());
        this.FindControl<TextBlock>("StageLabel")!.Text = "ERROR";
        this.FindControl<ProgressBar>("StartupProgress")!.IsVisible = false;
        this.FindControl<Button>("CloseButton")!.IsVisible = true;
    }

    private void CloseClick(object? sender, RoutedEventArgs e) => Close();
}
