using ImageTest.WebApp.Models;
using Microsoft.EntityFrameworkCore;

namespace ImageTest.WebApp.Data;

public sealed class AppDbContext(DbContextOptions<AppDbContext> options) : DbContext(options)
{
    public DbSet<TestRun> TestRuns => Set<TestRun>();
    public DbSet<TestResult> TestResults => Set<TestResult>();

    protected override void OnModelCreating(ModelBuilder modelBuilder)
    {
        modelBuilder.Entity<TestRun>(entity =>
        {
            entity.HasIndex(r => r.CreatedAt);
            entity.Property(r => r.Status).HasConversion<string>();
        });

        modelBuilder.Entity<TestResult>(entity =>
        {
            entity.HasIndex(r => r.RunId);
            entity.HasIndex(r => new { r.RunId, r.TestName }).IsUnique();
        });
    }
}
