namespace Dh4Launcher.Forms.Services;

public enum FanPatchState
{
    /// <summary>게임 폴더에 패치가 깔려 있지 않다.</summary>
    NotInstalled,
    /// <summary>d3d11.dll 이 있어 게임이 패치를 불러온다.</summary>
    Enabled,
    /// <summary>d3d11.dll 을 d3d11.dll.off 로 바꿔 둬서 원본으로 실행된다.</summary>
    Disabled,
}

/// <summary>패치에서 고를 수 있는 항목(패치 Setup.exe 의 체크 항목과 같다).</summary>
public record FanPatchOptions(
    bool Core = true,
    bool RandomItems = true,
    bool HintAll = true,
    bool StatCap = true,
    bool Slots = false,
    bool Speed = true);

/// <summary>
/// 비공식 "대항해시대4 HD 1.0.2 커스텀 패치"를 런처가 직접 깔고 켜고 끈다(패치 Setup.exe 를 쓰지 않음).
/// 패치는 d3d11.dll 프록시가 dh4mod.dll 을 불러오는 방식이라
/// d3d11.dll 이름만 바꾸면 언제든 원본으로 실행할 수 있다.
/// </summary>
public interface IFanPatchService
{
    FanPatchState GetState(string gameDir);

    /// <summary>패치 폴더(files.lst · config · files 가 있는 곳)인지.</summary>
    bool IsPatchSource(string dir);

    /// <summary>기억된 패치 폴더, 없으면 바탕화면·게임 폴더에서 찾는다. 못 찾으면 null.</summary>
    string? FindPatchSource(string? gameDir);

    /// <summary>패치 폴더의 파일을 게임 폴더에 맞추고(바뀐 것만 복사) 설정을 다시 쓴 뒤 켠다.</summary>
    void Install(string gameDir, string sourceDir, FanPatchOptions options);

    /// <summary>d3d11.dll → d3d11.dll.off. 나머지 파일은 남겨 두지만 아무도 읽지 않는다.</summary>
    void Disable(string gameDir);

    /// <summary>기억된 패치 폴더(레지스트리).</summary>
    string? SourceDir { get; set; }

    /// <summary>패치 버전으로 실행할지(레지스트리). 기억된 값이 없으면 null.</summary>
    bool? PreferPatch { get; set; }

    /// <summary>기억된 패치 항목(레지스트리).</summary>
    FanPatchOptions Options { get; set; }
}
