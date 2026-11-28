using System.IO;
using System.Text;
using Microsoft.Win32;

namespace Dh4Launcher.Forms.Services;

public class GamePluginService : IGamePluginService
{
    private const string OwnKey = @"SOFTWARE\Dh4Launcher";
    private const string EnabledValue = "GamePluginsEnabled";
    private const string SaveKeyValue = "SaveKeyVk";
    private const string SkipLogoValue = "SkipIntroLogo";
    private const string SkipOpeningValue = "SkipIntroOpening";

    private const string LoaderDll = "dinput8.dll";
    private const string UtilDir = "DK4HDUtil";
    public const byte DefaultSaveKeyVk = 0x56; // V

    /// <summary>런처와 함께 배포하는 플러그인. SampleUtilKR(예제)은 넣지 않는다.</summary>
    private static readonly string[] Plugins =
        ["MenuUtilKR.plugin", "KeyMapKR.plugin", "WorldMapKR.plugin", "SaveKeyKR.plugin", "SkipIntroKR.plugin",
         "RoutePanelKR.plugin", "FastForwardKR.plugin"];

    // 우리 로더에는 플러그인 폴더 경로 서식 문자열이 UTF-16 으로 들어 있다(Dh4Loader).
    private static readonly byte[] LoaderMarker = Encoding.Unicode.GetBytes(@"\DK4HDUtil");

    private static string BundleDir => Path.Combine(AppContext.BaseDirectory, "plugins");

    public bool IsBundled
        => File.Exists(Path.Combine(BundleDir, LoaderDll))
           && Plugins.All(p => File.Exists(Path.Combine(BundleDir, p)));

    public GamePluginState GetState(string gameDir)
    {
        var loader = Path.Combine(gameDir, LoaderDll);
        if (!File.Exists(loader))
            return GamePluginState.NotInstalled;
        return IsOurLoader(loader) ? GamePluginState.Installed : GamePluginState.Foreign;
    }

    public void Install(string gameDir)
    {
        if (!IsBundled)
            throw new InvalidOperationException("런처에 플러그인 파일이 없습니다.");
        if (GetState(gameDir) == GamePluginState.Foreign)
            throw new InvalidOperationException("게임 폴더에 다른 프로그램의 dinput8.dll 이 있습니다.");

        var util = Path.Combine(gameDir, UtilDir);
        Directory.CreateDirectory(util);
        foreach (var p in Plugins)
            CopyIfChanged(Path.Combine(BundleDir, p), Path.Combine(util, p));
        WriteSaveKey(gameDir);
        WriteSkipIntro(gameDir);

        // 로더는 마지막에 둔다. 중간에 실패해도 반쯤 깔린 플러그인을 게임이 읽지 않게.
        CopyIfChanged(Path.Combine(BundleDir, LoaderDll), Path.Combine(gameDir, LoaderDll));
    }

    public void Uninstall(string gameDir)
    {
        if (GetState(gameDir) == GamePluginState.Installed)
            File.Delete(Path.Combine(gameDir, LoaderDll));
    }

    public void WriteSaveKey(string gameDir)
    {
        var util = Path.Combine(gameDir, UtilDir);
        if (!Directory.Exists(util))
            return;
        var text = "; DK4HD 저장 키 (SaveKeyKR) — 런처 키설정 탭에서 바꾼다\r\n"
                   + "[SaveKey]\r\n"
                   + $"Key=0x{SaveKeyVk:X2}\r\n";
        WriteIniIfChanged(Path.Combine(util, "savekey.ini"), text);
    }

    public void WriteSkipIntro(string gameDir)
    {
        var util = Path.Combine(gameDir, UtilDir);
        if (!Directory.Exists(util))
            return;
        var text = "; 시작할 때 로고·오프닝 건너뛰기 (SkipIntroKR) — 런처 설정 탭에서 바꾼다\r\n"
                   + "[SkipIntro]\r\n"
                   + $"Logo={(SkipLogo ? 1 : 0)}\r\n"
                   + $"Opening={(SkipOpening ? 1 : 0)}\r\n";
        WriteIniIfChanged(Path.Combine(util, "skipintro.ini"), text);
    }

    public bool SkipLogo
    {
        get => ReadFlag(SkipLogoValue);
        set => WriteFlag(SkipLogoValue, value);
    }

    public bool SkipOpening
    {
        get => ReadFlag(SkipOpeningValue);
        set => WriteFlag(SkipOpeningValue, value);
    }

    private static bool ReadFlag(string name)
    {
        using var key = Registry.CurrentUser.OpenSubKey(OwnKey);
        return key?.GetValue(name) is int v && v != 0;
    }

    private static void WriteFlag(string name, bool value)
    {
        using var key = Registry.CurrentUser.CreateSubKey(OwnKey, writable: true);
        key.SetValue(name, value ? 1 : 0, RegistryValueKind.DWord);
    }

    /// <summary>GetPrivateProfileString 은 BOM 있는 UTF-16 을 읽는다(한글 주석이 깨지지 않게).</summary>
    private static void WriteIniIfChanged(string path, string text)
    {
        var bytes = Encoding.Unicode.GetPreamble().Concat(Encoding.Unicode.GetBytes(text)).ToArray();
        if (!File.Exists(path) || !File.ReadAllBytes(path).AsSpan().SequenceEqual(bytes))
            File.WriteAllBytes(path, bytes);
    }

    public bool Enabled
    {
        get
        {
            using var key = Registry.CurrentUser.OpenSubKey(OwnKey);
            return key?.GetValue(EnabledValue) is not int v || v != 0;
        }
        set
        {
            using var key = Registry.CurrentUser.CreateSubKey(OwnKey, writable: true);
            key.SetValue(EnabledValue, value ? 1 : 0, RegistryValueKind.DWord);
        }
    }

    public byte SaveKeyVk
    {
        get
        {
            using var key = Registry.CurrentUser.OpenSubKey(OwnKey);
            return key?.GetValue(SaveKeyValue) is int v && v is > 0 and < 256 ? (byte)v : DefaultSaveKeyVk;
        }
        set
        {
            using var key = Registry.CurrentUser.CreateSubKey(OwnKey, writable: true);
            key.SetValue(SaveKeyValue, (int)value, RegistryValueKind.DWord);
        }
    }

    private static bool IsOurLoader(string path)
    {
        try
        {
            return File.ReadAllBytes(path).AsSpan().IndexOf(LoaderMarker) >= 0;
        }
        catch (IOException)
        {
            return false;
        }
    }

    private static void CopyIfChanged(string src, string dest)
    {
        if (File.Exists(dest))
        {
            var a = new FileInfo(src);
            var b = new FileInfo(dest);
            if (a.Length == b.Length && File.ReadAllBytes(src).AsSpan().SequenceEqual(File.ReadAllBytes(dest)))
                return;
        }
        File.Copy(src, dest, overwrite: true);
    }
}
