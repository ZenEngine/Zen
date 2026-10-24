using System.Text;

namespace ZenShaderBuild;

internal static class ShaderBuildTargetNaming
{
    public static string ToPathSegment(string targetName)
    {
        string value = string.IsNullOrWhiteSpace(targetName) ? "default" : targetName.Trim();
        StringBuilder result = new(value.Length);
        foreach (char c in value)
        {
            result.Append(IsSafePathChar(c) ? c : '_');
        }
        return result.Length == 0 ? "default" : result.ToString();
    }

    public static string ToCppIdentifier(string targetName)
    {
        string value = string.IsNullOrWhiteSpace(targetName) ? "default" : targetName.Trim();
        StringBuilder result = new(value.Length);
        foreach (char c in value)
        {
            result.Append(char.IsAsciiLetterOrDigit(c) || c == '_' ? c : '_');
        }

        if (result.Length == 0)
        {
            return "default";
        }
        if (char.IsAsciiDigit(result[0]))
        {
            result.Insert(0, '_');
        }
        return result.ToString();
    }

    public static string ToFileStem(string value)
    {
        string text = string.IsNullOrWhiteSpace(value) ? "shader" : value.Trim();
        StringBuilder result = new(text.Length);
        foreach (char c in text)
        {
            result.Append(IsSafePathChar(c) ? c : '_');
        }
        return result.Length == 0 ? "shader" : result.ToString();
    }

    private static bool IsSafePathChar(char c)
    {
        return char.IsAsciiLetterOrDigit(c) || c is '-' or '_' or '.';
    }
}
