using ImageTest.WebApp.Extensions;

namespace ImageTest.WebApp;

public static class Program
{
    public static void Main(string[] args)
    {
        var builder = WebApplication.CreateBuilder(args);

        builder.AddApplicationServices();

        var app = builder.Build();
        app.ConfigureApplicationPipeline();

        app.Run();
    }
}
