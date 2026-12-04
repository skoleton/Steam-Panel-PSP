using Microsoft.Win32;

internal static class BridgeLanguage
{
    internal static readonly string[] Names = { "English", "Čeština", "Русский", "日本語" };
    private const string Settings = @"Software\SteamPanelPSP";
    private static int selected = Read();

    internal static int Selected { get { return selected; } }

    private static int Read()
    {
        using (var key = Registry.CurrentUser.OpenSubKey(Settings))
        {
            object value = key == null ? null : key.GetValue("Language");
            return value is int && (int)value >= 0 && (int)value < Names.Length ? (int)value : 0;
        }
    }

    internal static void Save(int index)
    {
        if (index < 0 || index >= Names.Length) return;
        using (var key = Registry.CurrentUser.CreateSubKey(Settings))
            key.SetValue("Language", index, RegistryValueKind.DWord);
        selected = index;
    }

    internal static string Text(string en, string cs, string ru, string ja)
    {
        switch (selected)
        {
            case 1: return cs;
            case 2: return ru;
            case 3: return ja;
            default: return en;
        }
    }
}
