namespace Dh4Launcher.Forms.Services;

public enum GamePluginState
{
    /// <summary>게임 폴더에 dinput8.dll 이 없다.</summary>
    NotInstalled,
    /// <summary>우리 로더(dinput8.dll)가 깔려 있다.</summary>
    Installed,
    /// <summary>다른 프로그램의 dinput8.dll 이 있다. 건드리지 않는다.</summary>
    Foreign,
}

/// <summary>
/// 게임 내 플러그인(plugins-src)을 게임 폴더에 깔고 지운다.
/// 런처 옆 plugins\ 폴더에 든 로더(dinput8.dll)와 *.plugin 을 게임 폴더로 복사하는 방식이다.
///   게임폴더\dinput8.dll                  로더. 이 파일만 지우면 플러그인 전체가 꺼진다
///   게임폴더\DK4HDUtil\*.plugin           ≡ 메뉴 · 키 매핑 · R 세계지도 · 저장 키
///   게임폴더\DK4HDUtil\savekey.ini        저장 키 설정(SaveKeyKR 이 읽는다)
///   게임폴더\DK4HDUtil\skipintro.ini      로고·오프닝 건너뛰기 설정(SkipIntroKR 이 읽는다)
/// </summary>
public interface IGamePluginService
{
    /// <summary>런처에 플러그인 파일이 들어 있는지(개발 빌드에서 plugins-src 를 안 빌드했으면 false).</summary>
    bool IsBundled { get; }

    GamePluginState GetState(string gameDir);

    /// <summary>로더와 플러그인을 복사(바뀐 것만)하고 savekey.ini 를 쓴다. 남의 dinput8.dll 이 있으면 예외.</summary>
    void Install(string gameDir);

    /// <summary>우리 dinput8.dll 만 지운다. 플러그인 파일은 남아도 아무도 읽지 않는다.</summary>
    void Uninstall(string gameDir);

    /// <summary>savekey.ini 만 다시 쓴다(DK4HDUtil 이 있을 때).</summary>
    void WriteSaveKey(string gameDir);

    /// <summary>skipintro.ini 만 다시 쓴다(DK4HDUtil 이 있을 때).</summary>
    void WriteSkipIntro(string gameDir);

    /// <summary>게임을 켤 때 회사 로고를 건너뛸지(레지스트리, 기본 false).</summary>
    bool SkipLogo { get; set; }

    /// <summary>게임을 켤 때 오프닝 애니메이션을 건너뛸지(레지스트리, 기본 false).</summary>
    bool SkipOpening { get; set; }

    /// <summary>게임 실행 때 플러그인을 쓸지(레지스트리, 기본 true).</summary>
    bool Enabled { get; set; }

    /// <summary>저장 화면을 여는 키(VK, 레지스트리, 기본 V).</summary>
    byte SaveKeyVk { get; set; }
}
