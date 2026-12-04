using System;
using System.IO;
using System.Text.RegularExpressions;
using Microsoft.Win32;

internal sealed class SteamLogonStartup
{
    internal const string DebugArgument = "-cef-enable-debugging";
    private const string RunName = "Steam";
    private const string BackupName = "SteamStartupBackup";
    private readonly string runPath, settingsPath;
    private static readonly Regex Command = new Regex(
        @"^\s*(?:""(?<file>[^""]+)""|(?<file>[^""]+?\.exe))(?<args>\s.*|$)",
        RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
    private static readonly Regex DebugFlag = new Regex(@"(?:^|\s)""?-cef-enable-debugging""?(?=\s|$)",
        RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);

    internal SteamLogonStartup(string runPath = @"Software\Microsoft\Windows\CurrentVersion\Run",
        string settingsPath = @"Software\SteamPanelPSP")
    {
        this.runPath = runPath;
        this.settingsPath = settingsPath;
    }

    internal bool IsManaged
    {
        get { using (var state = Registry.CurrentUser.OpenSubKey(settingsPath)) return ReadBackup(state) != null; }
    }

    internal bool IsApplied
    {
        get
        {
            using (var state = Registry.CurrentUser.OpenSubKey(settingsPath))
            using (var run = Registry.CurrentUser.OpenSubKey(runPath))
            {
                var previous = ReadBackup(state);
                return previous != null && Matches(run, previous);
            }
        }
    }

    internal void Enable(string executable)
    {
        if (!Path.IsPathRooted(executable) || !File.Exists(executable))
            throw new InvalidOperationException(BridgeLanguage.Text("Steam installation not found.", "Instalaci Steamu se nepodařilo najít.",
                "Установка Steam не найдена.", "Steam のインストールが見つかりません。"));
        using (var state = Registry.CurrentUser.CreateSubKey(settingsPath))
        using (var run = Registry.CurrentUser.CreateSubKey(runPath))
        {
            if (ReadBackup(state) != null) return;
            object value = ReadRun(run);
            var type = value == null ? RegistryValueKind.String : run.GetValueKind(RunName);
            if (value != null && (!(value is string) ||
                (type != RegistryValueKind.String && type != RegistryValueKind.ExpandString)))
                throw new InvalidOperationException(BridgeLanguage.Text("The Steam startup entry has an unsupported format.",
                    "Položka Steam má nepodporovaný formát.", "Неподдерживаемый формат записи автозапуска Steam.", "Steam の自動起動項目の形式に対応していません。"));
            var original = value as string;
            string arguments = " -silent";
            if (original != null)
            {
                var match = Command.Match(original);
                if (!match.Success) throw new InvalidOperationException(BridgeLanguage.Text("Could not read the Steam startup command.",
                    "Příkaz pro start Steamu nelze rozpoznat.", "Не удалось прочитать команду запуска Steam.", "Steam の起動コマンドを読み取れませんでした。"));
                var previousFile = match.Groups["file"].Value;
                if (type == RegistryValueKind.ExpandString)
                    previousFile = Environment.ExpandEnvironmentVariables(previousFile);
                if (!Path.IsPathRooted(previousFile) ||
                    !String.Equals(Path.GetFullPath(previousFile), Path.GetFullPath(executable), StringComparison.OrdinalIgnoreCase))
                    throw new InvalidOperationException(BridgeLanguage.Text("The startup entry points to another program or Steam installation.",
                        "Položka Steam spouští jiný program nebo jinou instalaci Steamu.",
                        "Запись автозапуска указывает на другую программу или установку Steam.",
                        "自動起動項目は別のプログラムまたは Steam の別のインストールを指しています。"));
                arguments = match.Groups["args"].Value.TrimEnd();
            }
            if (!DebugFlag.IsMatch(arguments)) arguments += " " + DebugArgument;
            string updated = "\"" + executable + "\"" + arguments;
            if (updated.Length > 260) throw new InvalidOperationException(BridgeLanguage.Text("The command is too long for Windows startup.",
                "Příkaz je pro automatický start Windows příliš dlouhý.", "Команда слишком длинная для автозапуска Windows.", "Windows の自動起動に指定するコマンドが長すぎます。"));
            var backup = new[] { original == null ? "missing" : type.ToString(), original ?? "", updated };
            state.SetValue(BackupName, backup, RegistryValueKind.MultiString);
            try { run.SetValue(RunName, updated, type); }
            catch { state.DeleteValue(BackupName, false); throw; }
        }
    }

    internal void Disable()
    {
        using (var state = Registry.CurrentUser.OpenSubKey(settingsPath, true))
        using (var run = Registry.CurrentUser.OpenSubKey(runPath, true))
        {
            var backup = ReadBackup(state);
            if (backup == null) return;
            if (Matches(run, backup))
            {
                if (backup[0] == "missing") run.DeleteValue(RunName, false);
                else run.SetValue(RunName, backup[1], ValueKind(backup));
            }
            state.DeleteValue(BackupName, false);
        }
    }

    private static object ReadRun(RegistryKey run)
    {
        return run == null ? null : run.GetValue(RunName, null, RegistryValueOptions.DoNotExpandEnvironmentNames);
    }

    private static string[] ReadBackup(RegistryKey state)
    {
        var saved = state == null ? null : state.GetValue(BackupName) as string[];
        return saved != null && saved.Length == 3 &&
            (saved[0] == "missing" || saved[0] == "String" || saved[0] == "ExpandString") ? saved : null;
    }

    private static RegistryValueKind ValueKind(string[] backup)
    {
        return backup[0] == "ExpandString" ? RegistryValueKind.ExpandString : RegistryValueKind.String;
    }

    private static bool Matches(RegistryKey run, string[] backup)
    {
        return String.Equals(ReadRun(run) as string, backup[2], StringComparison.Ordinal) &&
            run.GetValueKind(RunName) == ValueKind(backup);
    }
}
