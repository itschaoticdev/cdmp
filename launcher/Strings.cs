// Crimson Desert Multiplayer launcher. SPDX-License-Identifier: GPL-3.0-only
using System.Globalization;

namespace Cdmp.Launcher;

/// <summary>
/// The launcher's languages. English is the key: T("Install") gives the text in the chosen language, or the
/// English one when there is no translation yet, so a new English line never shows up blank. Our testers are
/// mostly Korean and Spanish speakers; more languages are one more column in <see cref="Table"/>.
/// </summary>
internal static class L
{
    public static readonly (string Code, string Name)[] Languages = [("en", "English"), ("es", "Español"), ("ko", "한국어")];

    /// <summary>"en", "es" or "ko".</summary>
    public static string Current { get; private set; } = "en";

    /// <summary>Sets the language from the setting ("" = Windows' language when we have it, else English).</summary>
    public static void Use(string? setting)
    {
        var want = string.IsNullOrWhiteSpace(setting) ? CultureInfo.CurrentUICulture.TwoLetterISOLanguageName : setting.Trim().ToLowerInvariant();
        Current = Languages.Any(l => l.Code == want) ? want : "en";
    }

    public static string T(string english)
    {
        if (Current == "en" || !Table.TryGetValue(english, out var row)) return english;
        var text = Current switch { "es" => row.Es, "ko" => row.Ko, _ => null };
        return string.IsNullOrEmpty(text) ? english : text;
    }

    public static string F(string englishFormat, params object[] args) => string.Format(CultureInfo.CurrentCulture, T(englishFormat), args);

    /// <summary>Every English text with a translation. Keep them short: the window is 540 px wide.</summary>
    internal static readonly Dictionary<string, (string Es, string Ko)> Table = new()
    {
        ["Unofficial co-op mod, alpha {0}"] = ("Mod cooperativo no oficial, alfa {0}", "비공식 협동 모드, 알파 {0}"),
        ["Game"] = ("Juego", "게임"),
        ["Your name"] = ("Tu nombre", "이름"),
        ["Play"] = ("Jugar", "플레이"),
        ["Change..."] = ("Cambiar...", "변경..."),
        ["Install"] = ("Instalar", "설치"),
        ["Remove"] = ("Quitar", "제거"),
        ["Turn off"] = ("Apagar", "끄기"),
        ["Turn on"] = ("Encender", "켜기"),
        ["Host a game"] = ("Crear partida", "게임 호스트"),
        ["Join a friend"] = ("Unirse a un amigo", "친구에게 참가"),
        ["Copy"] = ("Copiar", "복사"),
        ["New code"] = ("Nuevo código", "새 코드"),
        ["Start Crimson Desert"] = ("Iniciar Crimson Desert", "Crimson Desert 시작"),
        ["Send logs"] = ("Enviar registros", "로그 보내기"),
        ["Save backups"] = ("Copias de partidas", "세이브 백업"),
        ["Co-op settings"] = ("Ajustes co-op", "협동 설정"),
        ["Voice chat (push to talk, uses your Steam microphone settings)"] = ("Chat de voz (pulsar para hablar, usa el micrófono de Steam)", "음성 채팅 (누르고 말하기, Steam 마이크 설정 사용)"),
        ["Revive your partner (hold E next to them when they are down)"] = ("Revivir a tu compañero (mantén E a su lado cuando caiga)", "동료 부활 (쓰러지면 옆에서 E 길게 누르기)"),
        ["Menus don't pause the world while in co-op"] = ("Los menús no pausan el mundo en co-op", "협동 중 메뉴를 열어도 세계가 멈추지 않음"),
        ["Show the other player's horse (test)"] = ("Mostrar el caballo del otro jugador (prueba)", "다른 플레이어의 말 표시 (테스트)"),
        ["Talk key:"] = ("Tecla para hablar:", "말하기 키:"),
        ["Enemies you fight together:"] = ("Enemigos que lucháis juntos:", "함께 싸우는 적:"),
        ["Both players should pick the same. Takes effect at the next Start."] = ("Los dos jugadores deberían elegir lo mismo. Se aplica en el próximo inicio.", "두 플레이어가 같은 설정을 고르세요. 다음 시작부터 적용됩니다."),
        ["Mouse 4 (side button)"] = ("Ratón 4 (botón lateral)", "마우스 4 (측면 버튼)"),
        ["Mouse 5 (side button)"] = ("Ratón 5 (botón lateral)", "마우스 5 (측면 버튼)"),
        ["Caps Lock"] = ("Bloq Mayús", "Caps Lock"),
        ["Normal (like solo)"] = ("Normal (como en solitario)", "보통 (솔로와 같음)"),
        ["Tougher x1.5 (default)"] = ("Más duros x1,5 (por defecto)", "더 강함 x1.5 (기본)"),
        ["Much tougher x2"] = ("Mucho más duros x2", "훨씬 강함 x2"),
        ["Save"] = ("Guardar", "저장"),
        ["Cancel"] = ("Cancelar", "취소"),
        ["Diagnose"] = ("Diagnóstico", "진단"),
        ["Refresh"] = ("Actualizar", "새로고침"),
        ["Join selected"] = ("Unirse", "선택한 게임 참가"),
        ["Language"] = ("Idioma", "언어"),
        ["Servers (public games)"] = ("Servidores (partidas públicas)", "서버 (공개 게임)"),
        ["Players"] = ("Jugadores", "인원"),
        ["Share my log live with the CDMP developer while playing"] =
            ("Compartir mi registro en directo con el desarrollador mientras juego", "플레이 중 로그를 CDMP 개발자와 실시간 공유"),
        ["Helps fix bugs. Includes your player name; room codes are removed. After a crash, the last log is sent once too."] =
            ("Ayuda a corregir fallos. Incluye tu nombre de jugador; los códigos de sala se quitan. Tras un cierre inesperado se envía también el último registro.",
             "버그 수정에 도움이 됩니다. 플레이어 이름이 포함되며 방 코드는 지워집니다. 게임이 튕기면 마지막 로그도 한 번 전송됩니다."),
        ["Update automatically (launcher and mod)"] = ("Actualizar automáticamente (lanzador y mod)", "자동 업데이트 (런처와 모드)"),
        ["List my game publicly (anyone can join)"] = ("Partida pública (cualquiera puede unirse)", "공개 게임으로 표시 (누구나 참가)"),
        ["Name in the list"] = ("Nombre en la lista", "목록에 표시할 이름"),
        ["Send this code to your friend, then press Start. Anyone with the code can join, so only share it with them."] =
            ("Envía este código a tu amigo y pulsa Iniciar. Cualquiera con el código puede unirse: compártelo solo con él.",
             "이 코드를 친구에게 보낸 뒤 시작을 누르세요. 코드가 있으면 누구나 참가할 수 있으니 친구에게만 알려 주세요."),
        ["Paste the code your friend sent you."] = ("Pega el código que te envió tu amigo.", "친구가 보낸 코드를 붙여 넣으세요."),
        ["That doesn't look like a code yet (16 letters and numbers)."] =
            ("Eso aún no parece un código (16 letras y números).", "아직 올바른 코드가 아닙니다 (영문자와 숫자 16자)."),
        ["Code OK. Your friend has to start their game first."] =
            ("Código correcto. Tu amigo tiene que iniciar su partida primero.", "코드 확인. 친구가 먼저 게임을 시작해야 합니다."),
        ["Crimson Desert not found. Click Change... and pick its folder."] =
            ("No se encontró Crimson Desert. Pulsa Cambiar... y elige su carpeta.", "Crimson Desert를 찾을 수 없습니다. 변경...을 눌러 게임 폴더를 선택하세요."),
        ["Mod {0} installed"] = ("Mod {0} instalado", "모드 {0} 설치됨"),
        ["Mod installed"] = ("Mod instalado", "모드 설치됨"),
        ["Mod installed (older version, Start will update it)"] =
            ("Mod instalado (versión antigua, Iniciar lo actualiza)", "모드 설치됨 (이전 버전, 시작하면 업데이트됨)"),
        ["Another mod's winmm.dll is in the game folder"] =
            ("Hay un winmm.dll de otro mod en la carpeta del juego", "게임 폴더에 다른 모드의 winmm.dll이 있습니다"),
        ["Mod not installed (Start installs it)"] = ("Mod no instalado (Iniciar lo instala)", "모드 미설치 (시작하면 설치됨)"),
        ["Mod turned off: the game starts without co-op. Your settings are kept."] =
            ("Mod apagado: el juego se inicia sin cooperativo. Tu configuración se conserva.", "모드 꺼짐: 게임이 협동 없이 시작됩니다. 설정은 유지됩니다."),
        ["Not affiliated with Pearl Abyss. Free and open source (GPL-3.0). "] =
            ("Sin relación con Pearl Abyss. Libre y de código abierto (GPL-3.0). ", "Pearl Abyss와 무관합니다. 무료 오픈 소스 (GPL-3.0). "),
        ["Guide and source"] = ("Guía y código", "가이드와 소스"),
        ["Game updated: co-op is off until CDMP catches up. The game itself runs normally (solo)."] =
            ("Juego actualizado: el cooperativo está apagado hasta que CDMP se actualice. El juego funciona con normalidad (en solitario).",
             "게임이 업데이트됨: CDMP가 업데이트될 때까지 협동이 꺼집니다. 게임 자체는 평소처럼 (싱글) 실행됩니다."),
        ["Diagnose zip on your Desktop (path copied). Post it in #bug-reports with what happened."] =
            ("Zip de diagnóstico en tu escritorio (ruta copiada). Publícalo en #bug-reports con lo que pasó.",
             "진단 zip이 바탕 화면에 저장됨 (경로 복사됨). 무슨 일이 있었는지와 함께 #bug-reports에 올려 주세요."),
        ["The mod is off. Turn it on and start co-op?"] = ("El mod está apagado. ¿Encenderlo e iniciar el cooperativo?", "모드가 꺼져 있습니다. 켜고 협동을 시작할까요?"),
    };
}
