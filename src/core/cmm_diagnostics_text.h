#pragma once

#include <array>
#include <string_view>

namespace cmm {

// 诊断环境的完整多语言文字，顺序与逐项信息行一致。
// Complete localized text for the diagnostics environment, ordered to match its information rows.
struct DiagnosticsText {
    std::string_view language;
    std::array<const char*, 14> labels;
    const char* disconnected;
    const char* color_mode;
    const char* reference_white;
    const char* in_use;
    const char* total;
    const char* vram;
    const char* mods;
    const char* layers;
};

inline const DiagnosticsText& GetDiagnosticsText(std::string_view language) {
    static constexpr DiagnosticsText translations[] = {
        { "eng", { "Version", "Game", "Renderer", "Presented frames", "Display", "GPU", "CPU", "Memory", "Windows", "Language", "Mods", "Period", "Config file", "Log file" },
          "Not connected", "Color mode", "Reference white", "in use", "total", "VRAM", "mods", "overlay layers" },
        { "zho-cn", { "版本", "游戏", "渲染器", "已呈现帧数", "显示器", "显卡", "处理器", "内存", "Windows", "语言", "模组", "统计周期", "配置文件", "日志文件" },
          "未连接", "色彩模式", "参考白亮度", "已用", "总量", "显存", "个模组", "个叠加层" },
        { "zho-tw", { "版本", "遊戲", "渲染器", "已呈現影格數", "顯示器", "顯示卡", "處理器", "記憶體", "Windows", "語言", "模組", "統計週期", "設定檔", "日誌檔" },
          "未連接", "色彩模式", "參考白亮度", "已用", "總量", "顯存", "個模組", "個疊加層" },
        { "kor", { "버전", "게임", "렌더러", "표시된 프레임", "디스플레이", "GPU", "CPU", "메모리", "Windows", "언어", "모드", "통계 주기", "설정 파일", "로그 파일" },
          "연결되지 않음", "색상 모드", "기준 백색", "사용 중", "전체", "VRAM", "모드", "오버레이 레이어" },
        { "jpn", { "バージョン", "ゲーム", "レンダラー", "表示フレーム数", "ディスプレイ", "GPU", "CPU", "メモリ", "Windows", "言語", "Mod", "集計間隔", "設定ファイル", "ログファイル" },
          "未接続", "カラーモード", "基準白色", "使用中", "合計", "VRAM", "Mod", "オーバーレイレイヤー" },
        { "ger", { "Version", "Spiel", "Renderer", "Präsentierte Frames", "Anzeige", "GPU", "CPU", "Arbeitsspeicher", "Windows", "Sprache", "Mods", "Intervall", "Konfigurationsdatei", "Protokolldatei" },
          "Nicht verbunden", "Farbmodus", "Referenzweiß", "belegt", "gesamt", "VRAM", "Mods", "Overlay-Ebenen" },
        { "fre", { "Version", "Jeu", "Moteur de rendu", "Images présentées", "Écran", "GPU", "CPU", "Mémoire", "Windows", "Langue", "Mods", "Intervalle", "Fichier de configuration", "Fichier journal" },
          "Non connecté", "Mode couleur", "Blanc de référence", "utilisés", "au total", "VRAM", "mods", "couches de superposition" },
        { "spa-es", { "Versión", "Juego", "Renderizador", "Fotogramas presentados", "Pantalla", "GPU", "CPU", "Memoria", "Windows", "Idioma", "Mods", "Intervalo", "Archivo de configuración", "Archivo de registro" },
          "Sin conexión", "Modo de color", "Blanco de referencia", "en uso", "en total", "VRAM", "mods", "capas superpuestas" },
        { "spa-mx", { "Versión", "Juego", "Renderizador", "Fotogramas presentados", "Pantalla", "GPU", "CPU", "Memoria", "Windows", "Idioma", "Mods", "Intervalo", "Archivo de configuración", "Archivo de registro" },
          "Sin conexión", "Modo de color", "Blanco de referencia", "en uso", "en total", "VRAM", "mods", "capas superpuestas" },
        { "por-br", { "Versão", "Jogo", "Renderizador", "Quadros apresentados", "Tela", "GPU", "CPU", "Memória", "Windows", "Idioma", "Mods", "Intervalo", "Arquivo de configuração", "Arquivo de registro" },
          "Não conectado", "Modo de cor", "Branco de referência", "em uso", "no total", "VRAM", "mods", "camadas de sobreposição" },
        { "rus", { "Версия", "Игра", "Рендерер", "Представлено кадров", "Дисплей", "GPU", "CPU", "Память", "Windows", "Язык", "Моды", "Интервал", "Файл настроек", "Файл журнала" },
          "Не подключено", "Цветовой режим", "Опорный белый", "занято", "всего", "Видеопамять", "модов", "слоёв наложения" },
        { "ita", { "Versione", "Gioco", "Renderer", "Fotogrammi presentati", "Schermo", "GPU", "CPU", "Memoria", "Windows", "Lingua", "Mod", "Intervallo", "File di configurazione", "File di registro" },
          "Non connesso", "Modalità colore", "Bianco di riferimento", "in uso", "totali", "VRAM", "mod", "livelli di sovrapposizione" },
        { "pol", { "Wersja", "Gra", "Renderer", "Wyświetlone klatki", "Ekran", "GPU", "CPU", "Pamięć", "Windows", "Język", "Mody", "Interwał", "Plik konfiguracji", "Plik dziennika" },
          "Brak połączenia", "Tryb kolorów", "Biel odniesienia", "w użyciu", "łącznie", "VRAM", "modów", "warstw nakładki" },
        { "tur", { "Sürüm", "Oyun", "İşleyici", "Sunulan kareler", "Ekran", "GPU", "CPU", "Bellek", "Windows", "Dil", "Modlar", "Aralık", "Yapılandırma dosyası", "Günlük dosyası" },
          "Bağlı değil", "Renk modu", "Referans beyazı", "kullanımda", "toplam", "VRAM", "mod", "bindirme katmanı" },
        { "ara", { "الإصدار", "اللعبة", "العارض", "الإطارات المعروضة", "الشاشة", "GPU", "CPU", "الذاكرة", "Windows", "اللغة", "المودات", "الفترة", "ملف الإعدادات", "ملف السجل" },
          "غير متصل", "وضع اللون", "الأبيض المرجعي", "مستخدم", "إجمالي", "ذاكرة الفيديو", "مودات", "طبقات تراكب" },
    };
    for (const auto& text : translations) if (text.language == language) return text;
    return translations[0];
}

// 结束 cmm 命名空间。
// End the cmm namespace.
}
