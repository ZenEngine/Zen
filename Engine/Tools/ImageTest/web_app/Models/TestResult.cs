using System.ComponentModel.DataAnnotations;
using System.ComponentModel.DataAnnotations.Schema;

namespace ImageTest.WebApp.Models;

/// <summary>1テストケース分の比較結果を管理するエンティティ。</summary>
public sealed class TestResult
{
    [Key]
    [DatabaseGenerated(DatabaseGeneratedOption.Identity)]
    public int Id { get; set; }

    public string RunId { get; set; } = string.Empty;
    public string TestName { get; set; } = string.Empty;

    public float MeanError { get; set; }
    public float MaxError { get; set; }
    public float PercentileP95 { get; set; }
    public float Threshold { get; set; }
    public bool Passed { get; set; }

    public int Width { get; set; }
    public int Height { get; set; }

    // 画像はファイルシステムに保存し、パスを記録する
    public string ReferenceImagePath { get; set; } = string.Empty;
    public string TestImagePath { get; set; } = string.Empty;
    public string DiffImagePath { get; set; } = string.Empty;

    [ForeignKey(nameof(RunId))]
    public TestRun? Run { get; set; }
}
