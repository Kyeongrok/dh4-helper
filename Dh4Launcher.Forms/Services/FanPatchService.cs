using System.IO;
using System.Text;
using Microsoft.Win32;

namespace Dh4Launcher.Forms.Services;

public class FanPatchService : IFanPatchService
{
    private const string OwnKey = @"SOFTWARE\Dh4Launcher";
    private const string PreferValue = "FanPatchEnabled";
    private const string SourceValue = "FanPatchSourceDir";
    private const string OptionsValue = "FanPatchOptions";

    private const string ProxyDll = "d3d11.dll";
    private const string ProxyDllOff = "d3d11.dll.off";
    private const string ModDll = "dh4mod.dll";

    public FanPatchState GetState(string gameDir)
    {
        // dh4mod.dll 이 없으면 d3d11.dll 이 있어도 이 패치가 아니다(ReShade 등). 건드리지 않는다.
        if (!File.Exists(Path.Combine(gameDir, ModDll)))
            return FanPatchState.NotInstalled;
        if (File.Exists(Path.Combine(gameDir, ProxyDll)))
            return FanPatchState.Enabled;
        if (File.Exists(Path.Combine(gameDir, ProxyDllOff)))
            return FanPatchState.Disabled;
        return FanPatchState.NotInstalled;
    }

    public bool IsPatchSource(string dir)
        => File.Exists(Path.Combine(dir, "files.lst"))
           && File.Exists(Path.Combine(dir, "config", "mod_base.txt"))
           && File.Exists(Path.Combine(dir, "files", "base", ModDll));

    public string? FindPatchSource(string? gameDir)
    {
        // 1) 사용자가 지정(또는 예전에 찾아 기억)한 폴더
        if (!string.IsNullOrEmpty(SourceDir) && IsPatchSource(SourceDir!))
            return SourceDir;

        // 2) 런처에 동봉된 패치(설치 폴더\fanpatch). 기억하지 않는다 — 런처 업데이트 때 경로가 바뀔 수 있다.
        var bundled = Path.Combine(AppContext.BaseDirectory, "fanpatch");
        if (IsPatchSource(bundled))
            return bundled;

        // 3) 바탕화면·게임 폴더 주변에서 찾기
        var roots = new List<string> { Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory) };
        if (!string.IsNullOrEmpty(gameDir))
        {
            roots.Add(gameDir!);
            var parent = Path.GetDirectoryName(gameDir);
            if (parent is not null)
                roots.Add(parent);
        }

        foreach (var root in roots.Distinct(StringComparer.OrdinalIgnoreCase))
        {
            if (!Directory.Exists(root))
                continue;
            foreach (var dir in Directory.EnumerateDirectories(root))
            {
                if (IsPatchSource(dir))
                {
                    SourceDir = dir;
                    return dir;
                }
            }
        }

        return null;
    }

    public void Install(string gameDir, string sourceDir, FanPatchOptions options)
    {
        if (!IsPatchSource(sourceDir))
            throw new InvalidOperationException("패치 폴더가 올바르지 않습니다(files.lst 없음).");

        var proxy = Path.Combine(gameDir, ProxyDll);
        if (File.Exists(proxy) && !File.Exists(Path.Combine(gameDir, ModDll)))
            throw new InvalidOperationException("게임 폴더에 다른 프로그램의 d3d11.dll 이 있습니다. 먼저 치워 주세요.");

        // 1) 파일 복사: base 는 항상, core 는 고른 경우만. 빼면 지운다.
        foreach (var line in ReadLines(Path.Combine(sourceDir, "files.lst")))
        {
            var group = line[0];
            var rel = line[1];
            var dest = Path.Combine(gameDir, rel);
            var want = group == "base" || (group == "core" && options.Core);
            if (want)
                CopyIfChanged(Path.Combine(sourceDir, "files", group, rel), dest);
            else if (group == "core" && File.Exists(dest))
                File.Delete(dest);
        }

        // 2) 아이콘 묶음(_mod\*.dk4): 원본 .dk4 + 패치 그림(g1tp) 으로 만든다. 원본은 고치지 않는다.
        var g1tpList = Path.Combine(sourceDir, "g1tp.lst");
        if (File.Exists(g1tpList))
        {
            foreach (var line in ReadLines(g1tpList))
            {
                // group \t 결과 \t 원본 \t g1tp
                var dest = Path.Combine(gameDir, line[1]);
                if (line[0] == "core" && options.Core)
                {
                    var built = G1tPatch.Build(
                        File.ReadAllBytes(Path.Combine(gameDir, line[2])),
                        File.ReadAllBytes(Path.Combine(sourceDir, "files", line[0], line[3])),
                        line[2]);
                    Directory.CreateDirectory(Path.GetDirectoryName(dest)!);
                    File.WriteAllBytes(dest, built);
                }
                else if (File.Exists(dest))
                {
                    File.Delete(dest);
                }
            }
        }

        // 3) 설정 파일: 설치기와 같은 순서로 이어 붙인다(뒤에 오는 값이 앞을 덮는다).
        var mods = new List<string> { "base" };
        if (options.Core) mods.Add("core");
        if (options.RandomItems) mods.Add("random");
        if (options.HintAll) mods.Add("hint");
        if (options.StatCap) mods.Add("statcap");
        if (options.Slots) mods.Add("slots");
        if (options.Speed) mods.Add("speed");
        WriteConfig(Path.Combine(gameDir, "dh4mod.txt"), sourceDir, mods.Select(m => $"mod_{m}.txt"));
        WriteConfig(Path.Combine(gameDir, "d3d11_proxy.txt"), sourceDir,
            new[] { "base", "core", "speed" }.Where(m => mods.Contains(m)).Select(m => $"proxy_{m}.txt"));

        // 4) 켜기: 예전에 꺼 둔 .off 는 새로 복사한 d3d11.dll 이 대신한다.
        var off = Path.Combine(gameDir, ProxyDllOff);
        if (File.Exists(off))
            File.Delete(off);
    }

    public void Disable(string gameDir)
    {
        if (GetState(gameDir) == FanPatchState.Enabled)
            File.Move(Path.Combine(gameDir, ProxyDll), Path.Combine(gameDir, ProxyDllOff), overwrite: true);
    }

    private static IEnumerable<string[]> ReadLines(string path)
        => File.ReadAllLines(path, Encoding.UTF8)
            .Select(l => l.Trim())
            .Where(l => l.Length > 0 && !l.StartsWith('#'))
            .Select(l => l.Split('\t'));

    private static void CopyIfChanged(string src, string dest)
    {
        var s = new FileInfo(src);
        var d = new FileInfo(dest);
        if (d.Exists && d.Length == s.Length && d.LastWriteTimeUtc == s.LastWriteTimeUtc)
            return;
        Directory.CreateDirectory(d.DirectoryName!);
        File.Copy(src, dest, overwrite: true);
    }

    private static void WriteConfig(string dest, string sourceDir, IEnumerable<string> parts)
    {
        var sb = new StringBuilder();
        foreach (var part in parts)
        {
            var path = Path.Combine(sourceDir, "config", part);
            if (!File.Exists(path))
                continue;
            sb.Append(File.ReadAllText(path, Encoding.UTF8).TrimEnd()).Append("\r\n");
        }
        File.WriteAllText(dest, sb.ToString(), new UTF8Encoding(false));
    }

    public bool? PreferPatch
    {
        get => ReadKey()?.GetValue(PreferValue) is int v ? v != 0 : null;
        set
        {
            using var key = Registry.CurrentUser.CreateSubKey(OwnKey, writable: true);
            if (value is null)
                key.DeleteValue(PreferValue, throwOnMissingValue: false);
            else
                key.SetValue(PreferValue, value.Value ? 1 : 0, RegistryValueKind.DWord);
        }
    }

    public string? SourceDir
    {
        get => ReadKey()?.GetValue(SourceValue) as string;
        set
        {
            using var key = Registry.CurrentUser.CreateSubKey(OwnKey, writable: true);
            if (string.IsNullOrEmpty(value))
                key.DeleteValue(SourceValue, throwOnMissingValue: false);
            else
                key.SetValue(SourceValue, value, RegistryValueKind.String);
        }
    }

    // "core,random,..." 처럼 켠 항목 이름만 저장한다.
    public FanPatchOptions Options
    {
        get
        {
            if (ReadKey()?.GetValue(OptionsValue) is not string s)
                return new FanPatchOptions();
            var set = s.Split(',', StringSplitOptions.RemoveEmptyEntries).ToHashSet();
            return new FanPatchOptions(set.Contains("core"), set.Contains("random"), set.Contains("hint"),
                set.Contains("statcap"), set.Contains("slots"), set.Contains("speed"));
        }
        set
        {
            var names = new List<string>();
            if (value.Core) names.Add("core");
            if (value.RandomItems) names.Add("random");
            if (value.HintAll) names.Add("hint");
            if (value.StatCap) names.Add("statcap");
            if (value.Slots) names.Add("slots");
            if (value.Speed) names.Add("speed");
            using var key = Registry.CurrentUser.CreateSubKey(OwnKey, writable: true);
            key.SetValue(OptionsValue, string.Join(',', names), RegistryValueKind.String);
        }
    }

    private static RegistryKey? ReadKey() => Registry.CurrentUser.OpenSubKey(OwnKey);
}

/// <summary>
/// 패치의 .g1tp(DH4GP1) 를 원본 G1T(.dk4) 에 적용한다.
/// DH4GP1: "DH4GP1\0\0", 원본 크기, 원본 그림 수, 항목 수, 그 뒤로 항목마다
/// (번호 int32, 0, 길이, 그림 데이터). 번호 ≥ 0 이면 그 그림을 바꾸고, -1 이면 뒤에 붙인다.
/// </summary>
internal static class G1tPatch
{
    public static byte[] Build(byte[] original, byte[] patch, string name)
    {
        if (Encoding.ASCII.GetString(patch, 0, 6) != "DH4GP1")
            throw new InvalidDataException($"{name}: 패치 그림 파일 형식이 아닙니다.");

        var origSize = BitConverter.ToInt32(patch, 8);
        var origCount = BitConverter.ToInt32(patch, 12);
        var entries = BitConverter.ToInt32(patch, 16);

        // G1T 머리: magic(8) 전체크기 표위치 그림수 플랫폼 확장수, 그 뒤 그림마다 플래그 4바이트.
        var tableOff = BitConverter.ToInt32(original, 12);
        var count = BitConverter.ToInt32(original, 16);
        var extCount = BitConverter.ToInt32(original, 24);
        if (original.Length != origSize || count != origCount || extCount != 0 || tableOff != 0x1C + count * 4)
            throw new InvalidDataException($"{name}: 게임 원본이 1.0.2 그대로가 아니라 패치를 적용할 수 없습니다.");

        var textures = new List<byte[]>(count + entries);
        for (var i = 0; i < count; i++)
        {
            var start = tableOff + BitConverter.ToInt32(original, tableOff + i * 4);
            var end = i + 1 < count ? tableOff + BitConverter.ToInt32(original, tableOff + (i + 1) * 4) : original.Length;
            textures.Add(original[start..end]);
        }

        var p = 20;
        for (var i = 0; i < entries; i++)
        {
            var index = BitConverter.ToInt32(patch, p);
            var length = BitConverter.ToInt32(patch, p + 8);
            var data = patch[(p + 12)..(p + 12 + length)];
            p += 12 + length;
            if (index < 0)
                textures.Add(data);
            else if (index < count)
                textures[index] = data;
            else
                throw new InvalidDataException($"{name}: 그림 번호 {index} 가 범위를 벗어났습니다.");
        }

        var n = textures.Count;
        var newTableOff = 0x1C + n * 4;
        using var ms = new MemoryStream();
        using var w = new BinaryWriter(ms);
        w.Write(original, 0, 8);           // magic
        w.Write(0);                        // 전체 크기(마지막에 채움)
        w.Write(newTableOff);
        w.Write(n);
        w.Write(BitConverter.ToInt32(original, 20)); // 플랫폼
        w.Write(0);                        // 확장 수
        for (var i = 0; i < n; i++)
            w.Write(i < count ? BitConverter.ToInt32(original, 0x1C + i * 4) : 0);

        var offset = n * 4;
        foreach (var t in textures)
        {
            w.Write(offset);
            offset += t.Length;
        }
        foreach (var t in textures)
            w.Write(t);

        w.Flush();
        var bytes = ms.ToArray();
        BitConverter.GetBytes(bytes.Length).CopyTo(bytes, 8);
        return bytes;
    }
}
