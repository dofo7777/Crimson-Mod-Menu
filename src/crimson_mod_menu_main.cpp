#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_version.h"
#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "mod_discovery/cmm_registry.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_overlay.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>

namespace {

HMODULE g_self_module = nullptr;
HANDLE  g_stop_event = nullptr;
HANDLE  g_save_event = nullptr;
HANDLE  g_worker = nullptr;
int     g_self_lang_index = 0;

const char* kSelfLanguages[] = {
    "Auto", "zho-cn", "zho-tw", "eng", "kor", "jpn", "ger", "fre",
    "spa-es", "spa-mx", "por-br", "rus", "ita", "pol", "tur", "ara"
};

struct LangText {
    const char* lang;
    const char* text;
};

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

const LangText kSelfLangTitle[] = {
    { "eng", "UI Language Override" }, { "zho-cn", "界面语言覆盖" }, { "zho-tw", "介面語言覆蓋" },
    { "kor", "UI 언어 재정의" }, { "jpn", "UI言語の上書き" }, { "ger", "UI-Sprache überschreiben" },
    { "fre", "Forcer la langue de l'interface" }, { "spa-es", "Anular idioma de la interfaz" }, { "spa-mx", "Anular idioma de la interfaz" },
    { "por-br", "Substituir idioma da interface" }, { "rus", "Переопределить язык интерфейса" }, { "ita", "Sostituisci lingua interfaccia" },
    { "pol", "Nadpisz język interfejsu" }, { "tur", "Arayüz dilini geçersiz kıl" }, { "ara", "تجاوز لغة الواجهة" }
};

const LangText kSelfLangDesc[] = {
    { "eng", "Selects display language for Mod Menu (Auto follows game language)." },
    { "zho-cn", "选择模组菜单的显示语言（Auto 为自动跟随游戏语言）。" },
    { "zho-tw", "選擇模組選單的顯示語言（Auto 為自動跟隨遊戲語言）。" },
    { "kor", "모드 메뉴 표시 언어를 선택합니다 (Auto는 게임 언어 자동 추적)." },
    { "jpn", "MODメニューの表示言語を選択します（Autoはゲーム言語に自動追従）。" },
    { "ger", "Wählt die Anzeigesprache für das Mod-Menü (Auto folgt der Spielsprache)." },
    { "fre", "Sélectionne la langue d'affichage du menu des mods (Auto suit la langue du jeu)." },
    { "spa-es", "Selecciona el idioma del menú de mods (Auto sigue el idioma del juego)." },
    { "spa-mx", "Selecciona el idioma del menú de mods (Auto sigue el idioma del juego)." },
    { "por-br", "Seleciona o idioma de exibição do menu de mods (Auto segue o idioma do jogo)." },
    { "rus", "Выбирает язык отображения меню модов (Auto следует языку игры)." },
    { "ita", "Seleziona la lingua del menu mod (Auto segue la lingua del gioco)." },
    { "pol", "Wybiera język wyświetlania menu modów (Auto podąża za językiem gry)." },
    { "tur", "Mod menüsü görüntüleme dilini seçer (Auto oyun dilini takip eder)." },
    { "ara", "يختار لغة عرض قائمة التعديلات (Auto يتبع لغة اللعبة)." }
};

const LangText kSelfAboutBody[] = {
    { "eng", "Native Settings-integrated Mod Menu host for Crimson Desert.\nConfig: CrimsonModMenu.ini\nSession log: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log in the game executable directory." },
    { "zho-cn", "《红色沙漠》原生设置界面模组菜单宿主。\n配置文件：CrimsonModMenu.ini\n会话日志：位于游戏可执行文件同级目录下的 CrimsonModMenu-YYYYMMDD-HHMMSSZ.log。" },
    { "zho-tw", "《赤血沙漠》原生設定介面模組選單宿主。\n設定檔：CrimsonModMenu.ini\n工作階段日誌：位於遊戲執行檔同級目錄下的 CrimsonModMenu-YYYYMMDD-HHMMSSZ.log。" },
    { "kor", "붉은사막 네이티브 설정 통합 모드 메뉴 호스트입니다.\n설정 파일: CrimsonModMenu.ini\n세션 로그: 게임 실행 파일 폴더의 CrimsonModMenu-YYYYMMDD-HHMMSSZ.log." },
    { "jpn", "紅の砂漠のネイティブ設定統合MODメニューホストです。\n設定ファイル: CrimsonModMenu.ini\nセッションログ: ゲーム実行ファイルと同じフォルダ内の CrimsonModMenu-YYYYMMDD-HHMMSSZ.log。" },
    { "ger", "Natives Mod-Einstellungsmenü für Crimson Desert.\nKonfiguration: CrimsonModMenu.ini\nSitzungsprotokoll: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log im Spielverzeichnis." },
    { "fre", "Hôte de menu de paramètres de mods natif pour Crimson Desert.\nConfiguration : CrimsonModMenu.ini\nJournal de session : CrimsonModMenu-YYYYMMDD-HHMMSSZ.log dans le dossier du jeu." },
    { "spa-es", "Menú nativo de ajustes de mods para Crimson Desert.\nConfiguración: CrimsonModMenu.ini\nRegistro de sesión: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log en la carpeta del ejecutable." },
    { "spa-mx", "Menú nativo de ajustes de mods para Crimson Desert.\nConfiguración: CrimsonModMenu.ini\nRegistro de sesión: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log en la carpeta del ejecutable." },
    { "por-br", "Menu nativo de configurações de mods para Crimson Desert.\nConfiguração: CrimsonModMenu.ini\nLog de sessão: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log na pasta do executável." },
    { "rus", "Встроенное меню настроек модов для Crimson Desert.\nКонфигурация: CrimsonModMenu.ini\nЖурнал сеанса: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log в папке с исполняемым файлом игры." },
    { "ita", "Menu impostazioni mod nativo per Crimson Desert.\nConfigurazione: CrimsonModMenu.ini\nLog di sessione: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log nella cartella dell'eseguibile." },
    { "pol", "Natywne menu ustawień modów dla Crimson Desert.\nKonfiguracja: CrimsonModMenu.ini\nDziennik sesji: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log w folderze pliku wykonywalnego." },
    { "tur", "Crimson Desert için yerel mod ayarları menüsü.\nYapılandırma: CrimsonModMenu.ini\nOturum günlüğü: Oyun çalıştırılabilir dizinindeki CrimsonModMenu-YYYYMMDD-HHMMSSZ.log." },
    { "ara", "مضيف قائمة إعدادات التعديلات المدمج للعبة Crimson Desert.\nملف الإعدادات: CrimsonModMenu.ini\nسجل الجلسة: CrimsonModMenu-YYYYMMDD-HHMMSSZ.log في مجلد ملف التشغيل." }
};

int FindLanguageIndex(const std::string& code) {
    auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string target = lower(code);
    for (int i = 0; i < static_cast<int>(std::size(kSelfLanguages)); ++i) {
        if (lower(kSelfLanguages[i]) == target) return i;
    }
    return 0;
}

void ApplySelfLanguageIndex(int idx) {
    g_self_lang_index = std::clamp(idx, 0, static_cast<int>(std::size(kSelfLanguages)) - 1);
    cmm::I18nManager::Instance().SetManualLanguageOverride(kSelfLanguages[g_self_lang_index]);
    cmm::HostConfigStore::Instance().UpdateLanguageOverride(kSelfLanguages[g_self_lang_index]);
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
    static thread_local CrimsonModSettingItem s_item;
    static thread_local CrimsonModSection s_sec;

    if (std::strcmp(tab_key, "General") == 0) {
        s_item = crimson::Dropdown(
            "General.Language",
            PickByLang(lang_code, kSelfLangTitle, std::size(kSelfLangTitle), "UI Language Override"),
            0, kSelfLanguages,
            PickByLang(lang_code, kSelfLangDesc, std::size(kSelfLangDesc), "Selects display language for Mod Menu."));
        s_item.current_value = crimson::Value(g_self_lang_index);
        s_sec = { "sec_self_general", PickByLang(lang_code, kSelfTabGeneral, std::size(kSelfTabGeneral), "General"), &s_item, 1 };
    } else if (std::strcmp(tab_key, "About") == 0) {
        s_item = crimson::LongText(
            "About.Info",
            PickByLang(lang_code, kSelfModName, std::size(kSelfModName), "Crimson Mod Menu"),
            PickByLang(lang_code, kSelfAboutBody, std::size(kSelfAboutBody), kSelfAboutBody[0].text));
        s_sec = { "sec_self_about", PickByLang(lang_code, kSelfTabAbout, std::size(kSelfTabAbout), "About"), &s_item, 1 };
    } else {
        return 0;
    }

    out_content->sections = &s_sec;
    out_content->section_count = 1;
    return 1;
}

void SelfOnSettingChanged(const char*, const char* key, const CrimsonSettingValue* val, void*) {
    if (!key || !val) return;
    if (std::strcmp(key, "General.Language") == 0 && val->type == CRIMSON_VALUE_INT) {
        ApplySelfLanguageIndex(val->int_val);
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab("CDModMenu", "");
    }
}

void SelfResetDefaults(const char* tab_key, void*) {
    if (!tab_key || std::strcmp(tab_key, "General") == 0) {
        ApplySelfLanguageIndex(0);
    }
}

void SelfSaveSettings(void*) {
    cmm::HostConfigStore::Instance().RequestAsyncSave();
    if (g_save_event) SetEvent(g_save_event);
}

void RegisterMenu() {
    cmm::HostConfigStore::Instance().InitDefaultPath();
    const auto cfg = cmm::HostConfigStore::Instance().Load();
    ApplySelfLanguageIndex(FindLanguageIndex(cfg.language_override));

    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.mod_id = "CDModMenu";
    reg.fallback_name = "Crimson Mod Menu";
    reg.mod_version = CRIMSON_MOD_MENU_VERSION_STRING;
    reg.mod_author = "Crimson Team";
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
