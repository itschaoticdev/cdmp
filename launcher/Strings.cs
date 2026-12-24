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
        ["Copy code"] = ("Copiar código", "코드 복사"),
        ["Copy invite"] = ("Copiar invitación", "초대 복사"),
        ["Invite copied. Paste it to your friend, then press Start."] = ("Invitación copiada. Pégasela a tu amigo y pulsa Iniciar.", "초대가 복사되었습니다. 친구에게 붙여넣어 보낸 뒤 시작을 누르세요."),
        ["Play Crimson Desert co-op with me!"] = ("¡Juega a Crimson Desert en cooperativo conmigo!", "나와 함께 Crimson Desert 협동 플레이해요!"),
        ["1. Get the CDMP launcher: {0}"] = ("1. Descarga el launcher de CDMP: {0}", "1. CDMP 런처 받기: {0}"),
        ["2. Pick \"Join a friend\" and paste this code: {0}"] = ("2. Elige \"Unirse a un amigo\" y pega este código: {0}", "2. \"친구에게 참가\"를 고르고 이 코드를 붙여넣기: {0}"),
        ["3. Tick: {0}"] = ("3. Marca: {0}", "3. 체크하기: {0}"),
        ["{0}. Press Start. We need the same game version."] = ("{0}. Pulsa Iniciar. Necesitamos la misma versión del juego.", "{0}. 시작을 누르세요. 게임 버전이 같아야 합니다."),
        ["Use Steam's network when it is faster (beta)"] = ("Usar la red de Steam cuando sea más rápida (beta)", "더 빠르면 Steam 네트워크 사용 (베타)"),
        ["Can lower your ping, most of all outside North America. You both need to tick this, and you can see each other's Steam account. For 2 players."] =
            ("Puede bajar el ping, sobre todo fuera de Norteamérica. Los dos tenéis que marcarlo y cada uno puede ver la cuenta de Steam del otro. Para 2 jugadores.",
             "핑이 낮아질 수 있습니다 (특히 북미 밖에서). 두 사람 모두 체크해야 하며 서로의 Steam 계정을 볼 수 있습니다. 2인 전용."),
        ["New code"] = ("Nuevo código", "새 코드"),
        ["Start Crimson Desert"] = ("Iniciar Crimson Desert", "Crimson Desert 시작"),
        ["Send logs"] = ("Enviar registros", "로그 보내기"),
        ["Save backups"] = ("Copias de partidas", "세이브 백업"),
        ["Share quests and boss fights with my friend (beta)"] = ("Compartir misiones y jefes con mi amigo (beta)", "친구와 퀘스트 및 보스전 공유 (베타)"),
        ["Finish a quest step you are both on and it finishes for both. Fight the same boss and damage from both of you counts. You both need to tick this. Your save is backed up first."] =
            ("Si uno termina un paso de misión en el que están los dos, se completa para ambos. Si luchan contra el mismo jefe, cuenta el daño de los dos. Los dos deben marcar esto. Antes se hace una copia de tu partida.",
             "둘 다 진행 중인 퀘스트 단계를 한 명이 끝내면 두 사람 모두 완료됩니다. 같은 보스와 싸우면 두 사람의 피해가 모두 적용됩니다. 두 사람 모두 체크해야 합니다. 먼저 세이브를 백업합니다."),
        ["Co-op settings"] = ("Ajustes co-op", "협동 설정"),
        ["Voice chat (push to talk, uses your Steam microphone settings)"] = ("Chat de voz (pulsar para hablar, usa el micrófono de Steam)", "음성 채팅 (누르고 말하기, Steam 마이크 설정 사용)"),
        ["Revive your partner (hold E next to them when they are down)"] = ("Revivir a tu compañero (mantén E a su lado cuando caiga)", "동료 부활 (쓰러지면 옆에서 E 길게 누르기)"),
        ["Menus don't pause the world while in co-op"] = ("Los menús no pausan el mundo en co-op", "협동 중 메뉴를 열어도 세계가 멈추지 않음"),
        ["Show the other player's horse (test)"] = ("Mostrar el caballo del otro jugador (prueba)", "다른 플레이어의 말 표시 (테스트)"),
        ["Room for 3 players (test: all three of you tick this)"] = ("Sala para 3 jugadores (prueba: marcadlo los tres)", "3인 방 (테스트: 세 명 모두 선택하세요)"),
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
        ["Press Copy invite and paste it to your friend, then press Start. Anyone with the code can join, so only share it with them."] =
            ("Pulsa Copiar invitación, pégasela a tu amigo y pulsa Iniciar. Cualquiera con el código puede unirse: compártelo solo con él.",
             "초대 복사를 눌러 친구에게 보낸 뒤 시작을 누르세요. 코드가 있으면 누구나 참가할 수 있으니 친구에게만 알려 주세요."),
        ["Paste the code or the whole invite your friend sent you."] = ("Pega el código que te envió tu amigo.", "친구가 보낸 코드를 붙여 넣으세요."),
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
        ["Mods"] = ("Mods", "모드"),
        ["Close"] = ("Cerrar", "닫기"),
        ["Open game folder"] = ("Abrir carpeta del juego", "게임 폴더 열기"),
        ["Pick the Crimson Desert folder first."] = ("Primero elige la carpeta de Crimson Desert.", "먼저 Crimson Desert 폴더를 선택하세요."),
        ["Other mods in the game folder. Untick one to turn it off (it moves to \"CDMP disabled mods\"). Takes effect at the next Start."] = ("Otros mods en la carpeta del juego. Desmarca uno para apagarlo (se mueve a \"CDMP disabled mods\"). Se aplica en el próximo inicio.", "게임 폴더의 다른 모드입니다. 체크를 해제하면 꺼집니다 (\"CDMP disabled mods\"로 이동). 다음 시작부터 적용됩니다."),
        ["No other .asi mods. CDMP is the only one."] = ("No hay otros mods .asi. CDMP es el único.", "다른 .asi 모드가 없습니다. CDMP만 있습니다."),
        ["{0} on, {1} off."] = ("{0} encendidos, {1} apagados.", "{0}개 켜짐, {1}개 꺼짐."),
        ["Loaders and overlays (always on, needed by the mods): {0}"] = ("Cargadores y overlays (siempre encendidos, los mods los necesitan): {0}", "로더와 오버레이 (항상 켜짐, 모드에 필요): {0}"),
        ["After your next co-op session this shows which mods you and the other player have different."] = ("Después de tu próxima sesión co-op, aquí verás qué mods tenéis distintos tú y el otro jugador.", "다음 협동 세션 후 여기에 상대방과 다른 모드가 표시됩니다."),
        ["Close the game first, then change mods."] = ("Cierra el juego primero y luego cambia los mods.", "먼저 게임을 닫은 다음 모드를 바꾸세요."),
        ["{0}: {1}"] = ("{0}: {1}", "{0}: {1}"),
        ["{0} is on from the next Start."] = ("{0} se enciende en el próximo inicio.", "{0}은(는) 다음 시작부터 켜집니다."),
        ["{0} is off from the next Start."] = ("{0} se apaga en el próximo inicio.", "{0}은(는) 다음 시작부터 꺼집니다."),
        ["the other player"] = ("el otro jugador", "상대방"),
        ["Last co-op: {0} had the same {1} other mod(s) as you."] = ("Último co-op: {0} tenía los mismos {1} mods que tú.", "지난 협동: {0}님은 당신과 같은 다른 모드 {1}개를 사용했습니다."),
        ["Last co-op: {0} had the same mods as you."] = ("Último co-op: {0} tenía los mismos mods que tú.", "지난 협동: {0}님은 당신과 같은 모드를 사용했습니다."),
        ["{0}: you have it, tick it above"] = ("{0}: lo tienes, márcalo arriba", "{0}: 이미 있습니다. 위에서 체크하세요"),
        ["{0}: you don't have it"] = ("{0}: no lo tienes", "{0}: 없음"),
        ["{0}: other version"] = ("{0}: otra versión", "{0}: 다른 버전"),
        ["find it"] = ("buscarlo", "찾기"),
        ["only you have: {0}"] = ("solo tú tienes: {0}", "당신만 있음: {0}"),
        ["only they have: {0}"] = ("solo el otro tiene: {0}", "상대만 있음: {0}"),
        ["other version: {0}"] = ("otra versión: {0}", "다른 버전: {0}"),
        ["Last co-op with {0}: {1}. For the smoothest game, use the same mods."] = ("Último co-op con {0}: {1}. Para jugar sin problemas, usad los mismos mods.", "{0}님과의 지난 협동: {1}. 가장 원활한 게임을 위해 같은 모드를 사용하세요."),
        ["CDMP itself stays on"] = ("CDMP siempre queda encendido", "CDMP 자체는 항상 켜져 있습니다"),
        ["not an .asi mod"] = ("no es un mod .asi", ".asi 모드가 아닙니다"),
        ["the file is gone"] = ("el archivo ya no está", "파일이 없습니다"),
        ["a mod with that name is already on"] = ("ya hay un mod encendido con ese nombre", "같은 이름의 모드가 이미 켜져 있습니다"),
        ["a copy is already in the disabled folder"] = ("ya hay una copia en la carpeta de mods apagados", "꺼진 모드 폴더에 이미 사본이 있습니다"),
        ["Windows would not move it (is the game running?)"] = ("Windows no pudo moverlo (¿el juego está abierto?)", "Windows가 옮기지 못했습니다 (게임이 실행 중인가요?)"),
    };
}
