#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_version.h"
#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "mod_discovery/cmm_registry.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_input.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <format>
#include <iterator>
#include <string>

namespace {

HMODULE g_self_module = nullptr;
HANDLE  g_stop_event = nullptr;
HANDLE  g_save_event = nullptr;
HANDLE  g_worker = nullptr;
int     g_self_lang_index = 0;

struct LangText {
    const char* lang;
    const char* text;
};

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

const char* PickByLang(const char* lang_code, const LangText* rows, std::size_t count, const char* fallback) {
    if (lang_code && lang_code[0]) {
        std::string norm(lang_code);
        for (char& c : norm) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (std::size_t i = 0; i < count; ++i) {
            if (norm == rows[i].lang) return rows[i].text;
        }
    }
    return fallback;
}

const LangText kSelfModName[] = {
    { "eng", "Crimson Mod Menu" }, { "zho-cn", "绯红模组菜单" }, { "zho-tw", "緋紅模組選單" },
    { "kor", "크림슨 모드 메뉴" }, { "jpn", "クリムゾンMODメニュー" }, { "ger", "Crimson Mod-Menü" },
    { "fre", "Menu des mods Crimson" }, { "spa-es", "Menú de mods Crimson" }, { "spa-mx", "Menú de mods Crimson" },
    { "por-br", "Menu de Mods Crimson" }, { "rus", "Меню модов Crimson" }, { "ita", "Menu mod Crimson" },
    { "pol", "Menu modów Crimson" }, { "tur", "Crimson Mod Menüsü" }, { "ara", "قائمة تعديلات Crimson" }
};

const LangText kSelfModDesc[] = {
    { "eng", "Unified native Mod Settings Menu host for Crimson Desert." },
    { "zho-cn", "《红色沙漠》原生设置界面模组菜单宿主。" },
    { "zho-tw", "《赤血沙漠》原生設定介面模組選單宿主。" },
    { "kor", "붉은사막 네이티브 설정 통합 모드 메뉴 호스트입니다." },
    { "jpn", "紅の砂漠のネイティブ設定統合MODメニューホストです。" },
    { "ger", "Natives Mod-Einstellungsmenü für Crimson Desert." },
    { "fre", "Hôte de menu de paramètres de mods natif pour Crimson Desert." },
    { "spa-es", "Menú nativo unificado de ajustes de mods para Crimson Desert." },
    { "spa-mx", "Menú nativo unificado de ajustes de mods para Crimson Desert." },
    { "por-br", "Menu nativo unificado de configurações de mods para Crimson Desert." },
    { "rus", "Единое встроенное меню настроек модов для Crimson Desert." },
    { "ita", "Host nativo unificato per il menu impostazioni mod di Crimson Desert." },
    { "pol", "Natywny host menu ustawień modów dla Crimson Desert." },
    { "tur", "Crimson Desert için birleşik yerel mod ayarları menüsü." },
    { "ara", "مضيف قائمة إعدادات التعديلات المدمج للعبة Crimson Desert." }
};

const LangText kSelfTabGeneral[] = {
    { "eng", "General" }, { "zho-cn", "常规" }, { "zho-tw", "一般" },
    { "kor", "일반" }, { "jpn", "一般" }, { "ger", "Allgemein" },
    { "fre", "Général" }, { "spa-es", "General" }, { "spa-mx", "General" },
    { "por-br", "Geral" }, { "rus", "Общие" }, { "ita", "Generale" },
    { "pol", "Ogólne" }, { "tur", "Genel" }, { "ara", "عام" }
};

const LangText kSelfTabAbout[] = {
    { "eng", "About" }, { "zho-cn", "关于" }, { "zho-tw", "關於" },
    { "kor", "정보" }, { "jpn", "概要" }, { "ger", "Über" },
    { "fre", "À propos" }, { "spa-es", "Acerca de" }, { "spa-mx", "Acerca de" },
    { "por-br", "Sobre" }, { "rus", "О моде" }, { "ita", "Informazioni" },
    { "pol", "O menu" }, { "tur", "Hakkında" }, { "ara", "حول" }
};

const LangText kSelfSecLocalization[] = {
    { "eng", "Language & Localization" }, { "zho-cn", "语言与本地化" }, { "zho-tw", "語言與本地化" },
    { "kor", "언어 및 현지화" }, { "jpn", "言語とローカライズ" }, { "ger", "Sprache & Lokalisierung" },
    { "fre", "Langue et localisation" }, { "spa-es", "Idioma y localización" }, { "spa-mx", "Idioma y localización" },
    { "por-br", "Idioma e localização" }, { "rus", "Язык и локализация" }, { "ita", "Lingua e localizzazione" },
    { "pol", "Język i lokalizacja" }, { "tur", "Dil ve Yerelleştirme" }, { "ara", "اللغة والتعريب" }
};

const LangText kSelfSecInput[] = {
    { "eng", "Menu Hotkeys" }, { "zho-cn", "菜单快捷键" }, { "zho-tw", "選單快速鍵" },
    { "kor", "메뉴 단축키" }, { "jpn", "メニューショートカット" }, { "ger", "Menü-Tastenkürzel" },
    { "fre", "Raccourcis du menu" }, { "spa-es", "Atajos del menú" }, { "spa-mx", "Atajos del menú" },
    { "por-br", "Atalhos do menu" }, { "rus", "Горячие клавиши меню" }, { "ita", "Scorciatoie del menu" },
    { "pol", "Skróty menu" }, { "tur", "Menü Kısayolları" }, { "ara", "اختصارات القائمة" }
};

const LangText kSelfSecPersistence[] = {
    { "eng", "Configuration & Saving" }, { "zho-cn", "配置与保存" }, { "zho-tw", "設定與儲存" },
    { "kor", "구성 및 저장" }, { "jpn", "設定と保存" }, { "ger", "Konfiguration & Speichern" },
    { "fre", "Configuration et sauvegarde" }, { "spa-es", "Configuración y guardado" }, { "spa-mx", "Configuración y guardado" },
    { "por-br", "Configuração e salvamento" }, { "rus", "Конфигурация и сохранение" }, { "ita", "Configurazione e salvataggio" },
    { "pol", "Konfiguracja i zapis" }, { "tur", "Yapılandırma ve Kaydetme" }, { "ara", "التكوين والحفظ" }
};

const LangText kSelfLangTitle[] = {
    { "eng", "UI Language" }, { "zho-cn", "界面语言" }, { "zho-tw", "介面語言" },
    { "kor", "UI 언어" }, { "jpn", "UI言語" }, { "ger", "UI-Sprache" },
    { "fre", "Langue de l'interface" }, { "spa-es", "Idioma de la interfaz" }, { "spa-mx", "Idioma de la interfaz" },
    { "por-br", "Idioma da interface" }, { "rus", "Язык интерфейса" }, { "ita", "Lingua dell'interfaccia" },
    { "pol", "Język interfejsu" }, { "tur", "Arayüz Dili" }, { "ara", "لغة الواجهة" }
};

const LangText kSelfLangDesc[] = {
    { "eng", "Selects the display language for Mod Menu. Automatic mode follows the system or game language." },
    { "zho-cn", "选择模组菜单的显示语言。自动模式将跟随系统或游戏当前语言。" },
    { "zho-tw", "選擇模組選單的顯示語言。自動模式將跟隨系統或遊戲目前語言。" },
    { "kor", "모드 메뉴 표시 언어를 선택합니다. 자동 모드는 시스템 또는 게임 언어를 따릅니다." },
    { "jpn", "MODメニューの表示言語を選択します。自動モードはシステムまたはゲームの言語に追従します。" },
    { "ger", "Wählt die Anzeigesprache für das Mod-Menü. Der automatische Modus folgt der System- oder Spielsprache." },
    { "fre", "Sélectionne la langue d'affichage du menu des mods. Le mode automatique suit la langue du système ou du jeu." },
    { "spa-es", "Selecciona el idioma del menú de mods. El modo automático sigue el idioma del sistema o del juego." },
    { "spa-mx", "Selecciona el idioma del menú de mods. El modo automático sigue el idioma del sistema o del juego." },
    { "por-br", "Seleciona o idioma de exibição do menu de mods. O modo automático segue o idioma do sistema ou do jogo." },
    { "rus", "Выбирает язык отображения меню модов. Автоматический режим следует языку системы или игры." },
    { "ita", "Seleziona la lingua del menu mod. La modalità automatica segue la lingua del sistema o del gioco." },
    { "pol", "Wybiera język wyświetlania menu modów. Tryb automatyczny podąża za językiem systemu lub gry." },
    { "tur", "Mod menüsü görüntüleme dilini seçer. Otomatik mod sistem veya oyun dilini takip eder." },
    { "ara", "يختار لغة عرض قائمة التعديلات. يتبع الوضع التلقائي لغة النظام أو اللعبة." }
};

const LangText kSelfToggleKeyTitle[] = {
    { "eng", "Keyboard Toggle Key" }, { "zho-cn", "键盘开关热键" }, { "zho-tw", "鍵盤開關熱鍵" },
    { "kor", "키보드 전환 키" }, { "jpn", "キーボード切替キー" }, { "ger", "Tastatur-Umschalttaste" },
    { "fre", "Touche d'ouverture (Clavier)" }, { "spa-es", "Tecla de apertura (Teclado)" }, { "spa-mx", "Tecla de apertura (Teclado)" },
    { "por-br", "Tecla de atalho (Teclado)" }, { "rus", "Клавиша открытия (Клавиатура)" }, { "ita", "Tasto apertura (Tastiera)" },
    { "pol", "Klawisz przełączania (Klawiatura)" }, { "tur", "Klavye Açma/Kapama Tuşu" }, { "ara", "مفتاح التبديل (لوحة المفاتيح)" }
};

const LangText kSelfToggleKeyDesc[] = {
    { "eng", "Keyboard key or combination used to open and close Crimson Mod Menu in-game." },
    { "zho-cn", "在游戏中打开或关闭绯红模组菜单的键盘按键或组合键。" },
    { "zho-tw", "在遊戲中開啟或關閉緋紅模組選單的鍵盤按鍵或組合鍵。" },
    { "kor", "게임 내에서 크림슨 모드 메뉴를 열고 닫는 키보드 키 또는 조합입니다." },
    { "jpn", "ゲーム内でクリムゾンMODメニューを開閉するキーボードキーまたは組み合わせです。" },
    { "ger", "Tastaturtaste oder -kombination zum Öffnen und Schließen des Mod-Menüs im Spiel." },
    { "fre", "Touche ou combinaison clavier pour ouvrir et fermer le menu des mods en jeu." },
    { "spa-es", "Tecla o combinación de teclado para abrir y cerrar el menú de mods en el juego." },
    { "spa-mx", "Tecla o combinación de teclado para abrir y cerrar el menú de mods en el juego." },
    { "por-br", "Tecla ou combinação de teclado para abrir e fechar o menu de mods no jogo." },
    { "rus", "Клавиша или комбинация клавиатуры для открытия и закрытия меню модов в игре." },
    { "ita", "Tasto o combinazione da tastiera per aprire e chiudere il menu mod in gioco." },
    { "pol", "Klawisz lub kombinacja klawiszy do otwierania i zamykania menu modów w grze." },
    { "tur", "Oyun içinde Crimson Mod Menüsü'nü açıp kapatmak için kullanılan klavye tuşu veya kombinasyonu." },
    { "ara", "مفتاح أو تركيبة لوحة المفاتيح لفتح وإغلاق قائمة التعديلات داخل اللعبة." }
};

const LangText kSelfPadToggleTitle[] = {
    { "eng", "Gamepad Toggle Combo" }, { "zho-cn", "手柄开关组合键" }, { "zho-tw", "手把開關組合鍵" },
    { "kor", "게임패드 전환 조합" }, { "jpn", "コントローラー切替操作" }, { "ger", "Gamepad-Kombination" },
    { "fre", "Combinaison manette" }, { "spa-es", "Combinación de mando" }, { "spa-mx", "Combinación de control" },
    { "por-br", "Combinação no controle" }, { "rus", "Комбинация геймпада" }, { "ita", "Combinazione gamepad" },
    { "pol", "Kombinacja na padzie" }, { "tur", "Oyun Kolu Kombinasyonu" }, { "ara", "تركيبة ذراع التحكم" }
};

const LangText kSelfPadToggleDesc[] = {
    { "eng", "Controller button combination used to open and close Crimson Mod Menu in-game." },
    { "zho-cn", "在游戏中打开或关闭绯红模组菜单的手柄按键组合。" },
    { "zho-tw", "在遊戲中開啟或關閉緋紅模組選單的手把按鍵組合。" },
    { "kor", "게임 내에서 크림슨 모드 메뉴를 열고 닫는 게임패드 버튼 조합입니다." },
    { "jpn", "ゲーム内でクリムゾンMODメニューを開閉するコントローラーのボタン組み合わせです。" },
    { "ger", "Controller-Tastenkombination zum Öffnen und Schließen des Mod-Menüs im Spiel." },
    { "fre", "Combinaison de boutons manette pour ouvrir et fermer le menu des mods en jeu." },
    { "spa-es", "Combinación de botones del mando para abrir y cerrar el menú de mods en el juego." },
    { "spa-mx", "Combinación de botones del control para abrir y cerrar el menú de mods en el juego." },
    { "por-br", "Combinação de botões do controle para abrir e fechar o menu de mods no jogo." },
    { "rus", "Комбинация кнопок геймпада для открытия и закрытия меню модов в игре." },
    { "ita", "Combinazione di pulsanti del gamepad per aprire e chiudere il menu mod in gioco." },
    { "pol", "Kombinacja przycisków na padzie do otwierania i zamykania menu modów w grze." },
    { "tur", "Oyun içinde Crimson Mod Menüsü'nü açıp kapatmak için kullanılan oyun kolu kombinasyonu." },
    { "ara", "تركيبة أزرار ذراع التحكم لفتح وإغلاق قائمة التعديلات داخل اللعبة." }
};

const LangText kSelfAutoSaveTitle[] = {
    { "eng", "Auto-Save on Change" }, { "zho-cn", "修改时自动保存" }, { "zho-tw", "修改時自動儲存" },
    { "kor", "변경 시 자동 저장" }, { "jpn", "変更時に自動保存" }, { "ger", "Bei Änderung automatisch speichern" },
    { "fre", "Sauvegarde auto. à la modification" }, { "spa-es", "Guardado automático al cambiar" }, { "spa-mx", "Guardado automático al cambiar" },
    { "por-br", "Salvar automaticamente ao alterar" }, { "rus", "Автосохранение при изменении" }, { "ita", "Salvataggio automatico alle modifiche" },
    { "pol", "Autozapis przy zmianie" }, { "tur", "Değişiklikte Otomatik Kaydet" }, { "ara", "الحفظ التلقائي عند التغيير" }
};

const LangText kSelfAutoSaveDesc[] = {
    { "eng", "Automatically saves settings to disk immediately after each modification. When disabled, changes are saved manually or upon leaving the mod page." },
    { "zho-cn", "开启后每次修改设置都会立即自动保存至磁盘；关闭后仅在手动点击保存或返回模组列表时写入磁盘。" },
    { "zho-tw", "開啟後每次修改設定都會立即自動儲存至磁碟；關閉後僅在手動點擊儲存或返回模組列表時寫入磁碟。" },
    { "kor", "설정을 변경할 때마다 즉시 디스크에 자동 저장합니다. 끄면 수동 저장 또는 모드 페이지 종료 시 저장됩니다." },
    { "jpn", "設定を変更するたびに即座にディスクへ自動保存します。無効時は手動保存または画面を閉じる際に保存されます。" },
    { "ger", "Speichert Einstellungen nach jeder Änderung sofort automatisch. Bei Deaktivierung wird manuell oder beim Verlassen gespeichert." },
    { "fre", "Enregistre automatiquement les paramètres après chaque modification. Sinon, sauvegarde manuelle ou à la fermeture." },
    { "spa-es", "Guarda automáticamente los ajustes tras cada cambio. Si se desactiva, se guarda manualmente o al salir." },
    { "spa-mx", "Guarda automáticamente los ajustes tras cada cambio. Si se desactiva, se guarda manualmente o al salir." },
    { "por-br", "Salva automaticamente as configurações após cada alteração. Quando desativado, salva manualmente ou ao sair." },
    { "rus", "Автоматически сохраняет настройки на диск после каждого изменения. При отключении — вручную или при выходе." },
    { "ita", "Salva automaticamente le impostazioni dopo ogni modifica. Se disattivato, salva manualmente o all'uscita." },
    { "pol", "Automatycznie zapisuje ustawienia po każdej zmianie. Po wyłączeniu zapisuje ręcznie lub przy wyjściu." },
    { "tur", "Her değişiklikten sonra ayarları otomatik olarak diske kaydeder. Kapalıysa yalnızca manuel olarak veya çıkarken kaydedilir." },
    { "ara", "يحفظ الإعدادات تلقائيًا على القرص بعد كل تعديل. عند التعطيل، يتم الحفظ يدويًا أو عند الخروج." }
};

struct AboutLabels {
    const char* lang;
    const char* version;
    const char* author;
    const char* language;
    const char* mods_loaded;
    const char* config_file;
    const char* session_log;
};

const AboutLabels kAboutLabels[] = {
    { "eng",    "Version",    "Author",    "Active Language",  "Loaded Mods",    "Config File",    "Session Log" },
    { "zho-cn", "版本",       "作者",      "当前语言",         "已加载模组",     "配置文件",       "会话日志" },
    { "zho-tw", "版本",       "作者",      "目前語言",         "已載入模組",     "設定檔",         "工作階段日誌" },
    { "kor",    "버전",       "작성자",    "활성 언어",        "로드된 모드",    "설정 파일",      "세션 로그" },
    { "jpn",    "バージョン", "作成者",    "現在の言語",       "読込済みMOD",    "設定ファイル",   "セッションログ" },
    { "ger",    "Version",    "Autor",     "Aktive Sprache",   "Geladene Mods",  "Konfiguration",  "Sitzungsprotokoll" },
    { "fre",    "Version",    "Auteur",    "Langue active",    "Mods chargés",   "Configuration",  "Journal" },
    { "spa-es", "Versión",    "Autor",     "Idioma activo",    "Mods cargados",  "Configuración",  "Registro" },
    { "spa-mx", "Versión",    "Autor",     "Idioma activo",    "Mods cargados",  "Configuración",  "Registro" },
    { "por-br", "Versão",     "Autor",     "Idioma ativo",     "Mods carregados","Configuração",   "Log da sessão" },
    { "rus",    "Версия",     "Автор",     "Текущий язык",     "Загружено модов","Конфигурация",   "Журнал сессии" },
    { "ita",    "Versione",   "Autore",    "Lingua attiva",    "Mod caricati",   "Configurazione", "Log sessione" },
    { "pol",    "Wersja",     "Autor",     "Aktywny język",    "Załadowane mody","Konfiguracja",   "Dziennik sesji" },
    { "tur",    "Sürüm",      "Yazar",     "Etkin Dil",        "Yüklü Modlar",   "Yapılandırma",   "Oturum Günlüğü" },
    { "ara",    "الإصدار",    "المؤلف",    "اللغة النشطة",     "التعديلات",      "ملف الإعدادات",  "سجل الجلسة" }
};

const AboutLabels& PickAboutLabels(const char* lang_code) {
    if (lang_code && lang_code[0]) {
        std::string norm(lang_code);
        for (char& c : norm) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const auto& row : kAboutLabels) {
            if (norm == row.lang) return row;
        }
    }
    return kAboutLabels[0];
}

void SyncInputBindingsFromConfig(const cmm::HostConfig& cfg) {
    cmm::OverlayInput::Instance().SetToggleBindings(cfg.toggle_key, cfg.gamepad_toggle);
}

void ApplySelfLanguageIndex(int idx) {
    const auto& langs = cmm::I18nManager::GetSupportedLanguages();
    g_self_lang_index = std::clamp(idx, 0, static_cast<int>(langs.size()) - 1);
    const char* code = langs[static_cast<std::size_t>(g_self_lang_index)].code;
    cmm::I18nManager::Instance().SetManualLanguageOverride(code);
    cmm::HostConfigStore::Instance().UpdateLanguageOverride(code);
}

int SelfGetModInfo(const char* lang_code, CrimsonModInfo* out_info, void*) {
    if (!out_info) return 0;
    out_info->mod_name = PickByLang(lang_code, kSelfModName, std::size(kSelfModName), "Crimson Mod Menu");
    out_info->mod_description = PickByLang(lang_code, kSelfModDesc, std::size(kSelfModDesc), "Unified native Mod Settings Menu host.");
    return 1;
}

int SelfGetTabs(const char* lang_code, CrimsonModTabList* out_tabs, void*) {
    if (!out_tabs) return 0;
    static thread_local CrimsonModTabDescriptor s_tabs[2];
    s_tabs[0] = { "General", PickByLang(lang_code, kSelfTabGeneral, std::size(kSelfTabGeneral), "General") };
    s_tabs[1] = { "About",   PickByLang(lang_code, kSelfTabAbout,   std::size(kSelfTabAbout),   "About") };
    out_tabs->tabs = s_tabs;
    out_tabs->tab_count = 2;
    return 1;
}

int SelfGetTabContent(const char* tab_key, const char* lang_code, CrimsonModTabContent* out_content, void*) {
    if (!tab_key || !out_content) return 0;

    if (std::strcmp(tab_key, "General") == 0) {
        static thread_local std::string s_auto_label;
        static thread_local std::array<const char*, 16> s_lang_names{};
        static thread_local std::string s_toggle_key;
        static thread_local std::string s_pad_toggle;
        static thread_local CrimsonModSettingItem s_loc_items[1];
        static thread_local CrimsonModSettingItem s_input_items[2];
        static thread_local CrimsonModSettingItem s_persist_items[1];
        static thread_local CrimsonModSection s_sections[3];

        const auto& langs = cmm::I18nManager::GetSupportedLanguages();
        s_auto_label = cmm::I18nManager::Instance().GetTextForLanguage(
            lang_code ? lang_code : "", "cmm_lang_auto", "Auto (System / Game)");
        s_lang_names[0] = s_auto_label.c_str();
        for (std::size_t i = 1; i < langs.size(); ++i) {
            s_lang_names[i] = langs[i].native_name;
        }

        const auto cfg = cmm::HostConfigStore::Instance().GetSnapshot();
        s_toggle_key = cfg.toggle_key;
        s_pad_toggle = cfg.gamepad_toggle;

        s_loc_items[0] = crimson::Item(
            CRIMSON_CONTROL_DROPDOWN,
            "General.Language",
            PickByLang(lang_code, kSelfLangTitle, std::size(kSelfLangTitle), "UI Language"),
            crimson::Value(0));
        s_loc_items[0].description = PickByLang(lang_code, kSelfLangDesc, std::size(kSelfLangDesc), kSelfLangDesc[0].text);
        s_loc_items[0].constraints.options = s_lang_names.data();
        s_loc_items[0].constraints.option_count = static_cast<uint32_t>(s_lang_names.size());
        s_loc_items[0].current_value = crimson::Value(g_self_lang_index);

        s_input_items[0] = crimson::Keybind(
            "General.ToggleKey",
            PickByLang(lang_code, kSelfToggleKeyTitle, std::size(kSelfToggleKeyTitle), "Keyboard Toggle Key"),
            "Key:0+116",
            PickByLang(lang_code, kSelfToggleKeyDesc, std::size(kSelfToggleKeyDesc), kSelfToggleKeyDesc[0].text));
        s_input_items[0].current_value = crimson::Value(s_toggle_key.c_str());

        s_input_items[1] = crimson::GamepadBind(
            "General.GamepadToggle",
            PickByLang(lang_code, kSelfPadToggleTitle, std::size(kSelfPadToggleTitle), "Gamepad Toggle Combo"),
            "Pad:288",
            PickByLang(lang_code, kSelfPadToggleDesc, std::size(kSelfPadToggleDesc), kSelfPadToggleDesc[0].text));
        s_input_items[1].current_value = crimson::Value(s_pad_toggle.c_str());

        s_persist_items[0] = crimson::Toggle(
            "General.AutoSave",
            PickByLang(lang_code, kSelfAutoSaveTitle, std::size(kSelfAutoSaveTitle), "Auto-Save on Change"),
            false,
            PickByLang(lang_code, kSelfAutoSaveDesc, std::size(kSelfAutoSaveDesc), kSelfAutoSaveDesc[0].text));
        s_persist_items[0].current_value = crimson::Value(cfg.auto_save);

        s_sections[0] = {
            "sec_self_localization",
            PickByLang(lang_code, kSelfSecLocalization, std::size(kSelfSecLocalization), "Language & Localization"),
            s_loc_items,
            1
        };
        s_sections[1] = {
            "sec_self_input",
            PickByLang(lang_code, kSelfSecInput, std::size(kSelfSecInput), "Menu Hotkeys"),
            s_input_items,
            2
        };
        s_sections[2] = {
            "sec_self_persistence",
            PickByLang(lang_code, kSelfSecPersistence, std::size(kSelfSecPersistence), "Configuration & Saving"),
            s_persist_items,
            1
        };

        out_content->sections = s_sections;
        out_content->section_count = 3;
        return 1;
    }

    if (std::strcmp(tab_key, "About") == 0) {
        static thread_local std::string s_about_body;
        static thread_local CrimsonModSettingItem s_item;
        static thread_local CrimsonModSection s_sec;

        const char* activeCode = (lang_code && lang_code[0]) ? lang_code : "eng";
        const auto& langDesc = cmm::I18nManager::FindLanguageDescriptor(activeCode);
        const auto& labels = PickAboutLabels(activeCode);
        const std::string cfgPath = WideToUtf8(cmm::HostConfigStore::Instance().GetPath());
        const std::string logPath = WideToUtf8(cmm::GetLogFilePath());
        const std::size_t modCount = cmm::ModRegistry::Instance().GetModCount();
        const char* modDesc = PickByLang(lang_code, kSelfModDesc, std::size(kSelfModDesc), kSelfModDesc[0].text);

        s_about_body = std::format(
            "{}\n\n"
            "{}: v{}\n"
            "{}: dofo7777\n"
            "{}: {}\n"
            "{}: {}\n"
            "{}: {}\n"
            "{}: {}",
            modDesc,
            labels.version, CRIMSON_MOD_MENU_VERSION_STRING,
            labels.author,
            labels.language, langDesc.native_name,
            labels.mods_loaded, modCount,
            labels.config_file, cfgPath.empty() ? "CrimsonModMenu.ini" : cfgPath,
            labels.session_log, logPath.empty() ? "-" : logPath);

        s_item = crimson::LongText(
            "About.Info",
            PickByLang(lang_code, kSelfModName, std::size(kSelfModName), "Crimson Mod Menu"),
            s_about_body.c_str());
        s_sec = {
            "sec_self_about",
            PickByLang(lang_code, kSelfTabAbout, std::size(kSelfTabAbout), "About"),
            &s_item,
            1
        };

        out_content->sections = &s_sec;
        out_content->section_count = 1;
        return 1;
    }

    return 0;
}

void SelfOnSettingChanged(const char*, const char* key, const CrimsonSettingValue* val, void*) {
    if (!key || !val) return;
    if (std::strcmp(key, "General.Language") == 0 && val->type == CRIMSON_VALUE_INT) {
        ApplySelfLanguageIndex(val->int_val);
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab("CDModMenu", "");
    } else if (std::strcmp(key, "General.ToggleKey") == 0 && val->type == CRIMSON_VALUE_STRING) {
        cmm::HostConfigStore::Instance().UpdateToggleKey(val->str_val ? val->str_val : "");
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    } else if (std::strcmp(key, "General.GamepadToggle") == 0 && val->type == CRIMSON_VALUE_STRING) {
        cmm::HostConfigStore::Instance().UpdateGamepadToggle(val->str_val ? val->str_val : "");
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    } else if (std::strcmp(key, "General.AutoSave") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateAutoSave(val->bool_val != 0);
    }
}

void SelfResetDefaults(const char* tab_key, void*) {
    if (!tab_key || std::strcmp(tab_key, "General") == 0) {
        cmm::HostConfigStore::Instance().ResetDefaults();
        ApplySelfLanguageIndex(0);
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab("CDModMenu", "");
    }
}

void SelfSaveSettings(void*) {
    cmm::HostConfigStore::Instance().RequestAsyncSave();
}

void RegisterMenu() {
    cmm::HostConfigStore::Instance().SetSaveWakeEvent(g_save_event);
    cmm::HostConfigStore::Instance().InitDefaultPath(g_self_module);
    const auto cfg = cmm::HostConfigStore::Instance().Load();
    ApplySelfLanguageIndex(cmm::I18nManager::FindLanguageOptionIndex(cfg.language_override));
    SyncInputBindingsFromConfig(cfg);

    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.mod_id = "CDModMenu";
    reg.fallback_name = "Crimson Mod Menu";
    reg.mod_version = CRIMSON_MOD_MENU_VERSION_STRING;
    reg.mod_author = "dofo7777";
    reg.has_homepage = 0;
    reg.get_mod_info = &SelfGetModInfo;
    reg.get_tabs = &SelfGetTabs;
    reg.get_tab_content = &SelfGetTabContent;
    reg.on_setting_changed = &SelfOnSettingChanged;
    reg.reset_defaults = &SelfResetDefaults;
    reg.save_settings = &SelfSaveSettings;
    cmm::ModRegistry::Instance().RegisterMod(&reg);

    if (!cmm::Overlay::Instance().Start(g_self_module)) {
        cmm::LogWarn("DXGI Present overlay failed to start");
    }
}

DWORD WINAPI RunMenu(void* pinned_module) {
    cmm::InstallCrashHandler();
    cmm::InitLog(g_self_module);
    if (WaitForSingleObject(g_stop_event, 150) == WAIT_TIMEOUT) {
        RegisterMenu();
        HANDLE wait_handles[2] = { g_stop_event, g_save_event };
        ULONGLONG last_sample = GetTickCount64();
        cmm::SampleLog();
        for (;;) {
            const DWORD res = WaitForMultipleObjects(2, wait_handles, FALSE, 5000);
            if (res == WAIT_OBJECT_0) break;
            if (res == WAIT_OBJECT_0 + 1) {
                cmm::HostConfigStore::Instance().FlushPendingSave();
            }
            const ULONGLONG now = GetTickCount64();
            if (now - last_sample >= 60000) {
                cmm::SampleLog();
                last_sample = now;
            }
        }
        cmm::HostConfigStore::Instance().SetSaveWakeEvent(nullptr);
        cmm::HostConfigStore::Instance().FlushPendingSave();
        cmm::Overlay::Instance().Stop();
    }
    cmm::UninstallCrashHandler();
    cmm::ShutdownLog();
    FreeLibraryAndExitThread(static_cast<HMODULE>(pinned_module), 0);
}

} // namespace

extern "C" CRIMSON_HOST_API void CrimsonModMenu_Shutdown() {
    if (g_worker && SetEvent(g_stop_event)) {
        WaitForSingleObject(g_worker, INFINITE);
    }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self_module = module;
        DisableThreadLibraryCalls(module);
        g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_save_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!g_stop_event || !g_save_event) {
            if (g_stop_event) CloseHandle(g_stop_event);
            if (g_save_event) CloseHandle(g_save_event);
            return FALSE;
        }
        HMODULE pin = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(&RunMenu), &pin)) {
            CloseHandle(g_stop_event);
            CloseHandle(g_save_event);
            return FALSE;
        }
        g_worker = CreateThread(nullptr, 0, RunMenu, pin, 0, nullptr);
        if (!g_worker) {
            CloseHandle(g_stop_event);
            CloseHandle(g_save_event);
            return FALSE;
        }
    } else if (reason == DLL_PROCESS_DETACH && !reserved && g_worker) {
        CloseHandle(g_worker);
        CloseHandle(g_stop_event);
        CloseHandle(g_save_event);
    }
    return TRUE;
}
