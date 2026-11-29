#include "overlay/cmm_system_fonts.h"
// Crimson Mod Menu 的 DLL 入口源文件：把自身注册为宿主模组，并启动 DXGI 叠加层与后台工作线程
// DLL entry source of Crimson Mod Menu: registers itself as the host mod, and starts the DXGI overlay plus the background worker thread
#include "crimson_mod_menu_helpers.hpp"
#include "crimson_mod_menu_version.h"
#include "cmm_licenses.h"
#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "core/cmm_callback_watchdog.h"
#include "mod_discovery/cmm_registry.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_about_puzzle.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <format>
#include <iterator>
#include <string>

namespace {

// 本 DLL 的模块句柄，用于解析自身路径和固定引用计数
// Handle of this DLL module, used to resolve its own path and pin the reference count
HMODULE g_self_module = nullptr;
// 停止事件：通知后台工作线程退出
// Stop event: tells the background worker thread to exit
HANDLE  g_stop_event = nullptr;
// 保存唤醒事件：配置有异步保存挂起时唤醒工作线程
// Save wake event: wakes the worker thread when an async config save is pending
HANDLE  g_save_event = nullptr;
// 后台工作线程句柄
// Handle of the background worker thread
HANDLE  g_worker = nullptr;
// 自身界面语言在支持语言列表中的索引
// Index of the self UI language within the supported-language list
int     g_self_lang_index = 0;

// 语言文本行：语言代码 + 对应的本地化字符串
// A language text row: language code plus its localized string
struct LangText {
    const char* lang;
    const char* text;
};

// 宽字符串转 UTF-8：先查询所需字节数，再执行转换
// Convert a wide string to UTF-8: query the required byte count first, then convert
std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

// 按语言代码从语言表中挑选文本；未命中时返回回退字符串
// Pick a text row by language code; return the fallback string when there is no match
const char* PickByLang(const char* lang_code, const LangText* rows, std::size_t count, const char* fallback) {
    // 把语言代码规范化为小写后逐行比较，实现不区分大小写的匹配
    // Normalize the language code to lowercase and compare row by row (case-insensitive match)
    if (lang_code && lang_code[0]) {
        std::string norm(lang_code);
        for (char& c : norm) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (std::size_t i = 0; i < count; ++i) {
            if (norm == rows[i].lang) return rows[i].text;
        }
    }
    return fallback;
}

// 模组名称在所有界面语言中保留原名，不进行翻译
// Preserve the original mod name in every UI language without translation
constexpr char kSelfModName[] = "Crimson Mod Menu";

// 模组描述的多语言表
// Localized table of the mod description
const LangText kSelfModDesc[] = {
    { "eng", "Mod menu for Crimson Desert" },
    { "zho-cn", "《红色沙漠》模组菜单" },
    { "zho-tw", "《赤血沙漠》模組選單" },
    { "kor", "붉은사막 모드 메뉴" },
    { "jpn", "『紅の砂漠』のMODメニュー" },
    { "ger", "Mod-Menü für Crimson Desert" },
    { "fre", "Menu de mods pour Crimson Desert" },
    { "spa-es", "Menú de mods para Crimson Desert" },
    { "spa-mx", "Menú de mods para Crimson Desert" },
    { "por-br", "Menu de mods para Crimson Desert" },
    { "rus", "Меню модов для Crimson Desert" },
    { "ita", "Menu mod per Crimson Desert" },
    { "pol", "Menu modów do Crimson Desert" },
    { "tur", "Crimson Desert için mod menüsü" },
    { "ara", "قائمة تعديلات للعبة Crimson Desert" }
};

// "General" 标签名的多语言表
// Localized names of the "General" tab
const LangText kSelfTabGeneral[] = {
    { "eng", "General" }, { "zho-cn", "常规" }, { "zho-tw", "一般" },
    { "kor", "일반" }, { "jpn", "一般" }, { "ger", "Allgemein" },
    { "fre", "Général" }, { "spa-es", "General" }, { "spa-mx", "General" },
    { "por-br", "Geral" }, { "rus", "Общие" }, { "ita", "Generale" },
    { "pol", "Ogólne" }, { "tur", "Genel" }, { "ara", "عام" }
};

// "About" 标签名的多语言表
// Localized names of the "About" tab
const LangText kSelfTabAbout[] = {
    { "eng", "About" }, { "zho-cn", "关于" }, { "zho-tw", "關於" },
    { "kor", "정보" }, { "jpn", "概要" }, { "ger", "Über" },
    { "fre", "À propos" }, { "spa-es", "Acerca de" }, { "spa-mx", "Acerca de" },
    { "por-br", "Sobre" }, { "rus", "О моде" }, { "ita", "Informazioni" },
    { "pol", "O menu" }, { "tur", "Hakkında" }, { "ara", "حول" }
};

// "Overlays" 标签名的多语言表
// Localized names of the "Overlays" tab
const LangText kSelfTabOverlays[] = {
    { "eng", "Overlays" }, { "zho-cn", "叠加层" }, { "zho-tw", "疊加層" },
    { "kor", "오버레이" }, { "jpn", "オーバーレイ" }, { "ger", "Overlays" },
    { "fre", "Superpositions" }, { "spa-es", "Superposiciones" }, { "spa-mx", "Superposiciones" },
    { "por-br", "Sobreposições" }, { "rus", "Оверлеи" }, { "ita", "Sovrapposizioni" },
    { "pol", "Nakładki" }, { "tur", "Bindirmeler" }, { "ara", "التراكبات" }
};

// "叠加层管理" 区块标题的多语言表
// Localized titles of the "Overlay Management" section
const LangText kSelfSecOverlays[] = {
    { "eng", "Overlay Management" }, { "zho-cn", "叠加层管理" }, { "zho-tw", "疊加層管理" },
    { "kor", "오버레이 관리" }, { "jpn", "オーバーレイ管理" }, { "ger", "Overlay-Verwaltung" },
    { "fre", "Gestion des superpositions" }, { "spa-es", "Gestión de superposiciones" }, { "spa-mx", "Gestión de superposiciones" },
    { "por-br", "Gerenciamento de sobreposições" }, { "rus", "Управление оверлеями" }, { "ita", "Gestione sovrapposizioni" },
    { "pol", "Zarządzanie nakładkami" }, { "tur", "Bindirme Yönetimi" }, { "ara", "إدارة التراكبات" }
};

// 无叠加层提示的多语言表
// Localized text for no registered overlays
const LangText kSelfOverlayEmptyDesc[] = {
    { "eng", "No mod overlay layers are currently registered.\nWhen other mods register overlays, they will appear here with toggles and render-order controls." },
    { "zho-cn", "当前没有已加载的 Mod 注册叠加层。\n当其他 Mod 注册叠加层时，将在此处列出，并可随时启用或禁用，也可调整渲染排序。" },
    { "zho-tw", "目前沒有已載入的 Mod 註冊疊加層。\n當其他 Mod 註冊疊加層時，將在此處列出，並可隨時啟用或停用，也可調整渲染排序。" },
    { "kor", "현재 등록된 모드 오버레이 레이어가 없습니다.\n다른 모드가 오버레이를 등록하면 여기에 표시되며 활성화/비활성화 및 렌더링 순서를 조정할 수 있습니다." },
    { "jpn", "現在登録されているMODオーバーレイレイヤーはありません。\n他のMODがオーバーレイを登録するとここに表示され、有効/無効の切り替えや描画順序の調整が可能です。" },
    { "ger", "Derzeit sind keine Mod-Overlay-Ebenen registriert.\nSobald andere Mods Overlays registrieren, erscheinen sie hier mit Ein-/Ausschaltern und Render-Reihenfolge." },
    { "fre", "Aucune superposition de mod n'est actuellement enregistrée.\nLorsque d'autres mods enregistrent des superpositions, elles apparaîtront ici avec des bascules et le contrôle de l'ordre d'affichage." },
    { "spa-es", "No hay capas de superposición de mods registradas actualmente.\nCuando otros mods registren superposiciones, aparecerán aquí con interruptores y control de orden de renderizado." },
    { "spa-mx", "No hay capas de superposición de mods registradas actualmente.\nCuando otros mods registren superposiciones, aparecerán aquí con interruptores y control de orden de renderizado." },
    { "por-br", "Nenhuma camada de sobreposição de mod registrada no momento.\nQuando outros mods registrarem sobreposições, elas aparecerão aqui com opções de ativação e controle de ordem de renderização." },
    { "rus", "В настоящее время слои оверлеев модов не зарегистрированы.\nКогда другие моды зарегистрируют оверлеи, они появятся здесь с переключателями и настройкой порядка отрисовки." },
    { "ita", "Nessun livello di sovrapposizione mod attualmente registrato.\nQuando altri mod registrano sovrapposizioni, appariranno qui con interruttori e controlli per l'ordine di rendering." },
    { "pol", "Obecnie nie zarejestrowano żadnych nakładek modów.\nGdy inne mody zarejestrują nakładki, pojawią się one tutaj z przełącznikami i kontrolą kolejności renderowania." },
    { "tur", "Şu anda kayıtlı mod bindirme katmanı bulunmamaktadır.\nDiğer modlar bindirme kaydettiğinde, burada açma/kapatma ve oluşturma sırası kontrolleriyle listelenecektir." },
    { "ara", "لا توجد طبقات تراكب للتعديلات مسجلة حاليًا.\nعندما تسجل التعديلات الأخرى تراكبات، ستظهر هنا مع مفاتيح تبديل وعناصر تحكم في ترتيب العرض." }
};

// 单个叠加层条目的自然功能说明多语言表（不含按键提示，按键提示由选中后的底部提示栏动态展示）
// Localized natural description of an overlay layer item (no inline hotkey instructions; keyguides appear dynamically when selected)
const LangText kSelfOverlayLayerDesc[] = {
    { "eng", "Controls the visibility and render order of this mod screen overlay. Lower order numbers draw first; higher order numbers appear on top." },
    { "zho-cn", "控制此 Mod 屏幕叠加层的启用状态与渲染顺序。序号越靠前越先绘制，序号越靠后显示越靠上。" },
    { "zho-tw", "控制此 Mod 螢幕疊加層的啟用狀態與渲染順序。序號越靠前越先繪製，序號越靠後顯示越靠上。" },
    { "kor", "이 모드 화면 오버레이의 표시 여부와 렌더링 순서를 관리합니다. 번호가 낮을수록 먼저 그려지고 높을수록 위에 표시됩니다." },
    { "jpn", "このMOD画面オーバーレイの有効/無効と描画順序を管理します。番号が小さいほど先に描画され、大きいほど前面に表示されます。" },
    { "ger", "Steuert Sichtbarkeit und Render-Reihenfolge dieser Mod-Overlay-Ebene. Niedrigere Nummern werden zuerst gezeichnet, höhere liegen darüber." },
    { "fre", "Contrôle l'activation et l'ordre d'affichage de cette superposition de mod. Les numéros inférieurs sont dessinés en premier, les supérieurs au-dessus." },
    { "spa-es", "Controla la visibilidad y el orden de renderizado de esta capa de superposición. Los números menores se dibujan primero y los mayores encima." },
    { "spa-mx", "Controla la visibilidad y el orden de renderizado de esta capa de superposición. Los números menores se dibujan primero y los mayores encima." },
    { "por-br", "Controla a visibilidade e a ordem de renderização desta camada de sobreposição. Números menores desenham primeiro e maiores ficam por cima." },
    { "rus", "Управляет включением и порядком отрисовки этого слоя оверлея. Слои с меньшим номером рисуются раньше, с большим — поверх." },
    { "ita", "Controlla l'attivazione e l'ordine di rendering di questo livello di sovrapposizione. I numeri più bassi vengono disegnati prima, i più alti sopra." },
    { "pol", "Zarządza widocznością i kolejnością renderowania tej warstwy nakładki. Niższe numery są rysowane najpierw, a wyższe na wierzchu." },
    { "tur", "Bu mod ekran bindirmesinin etkinleştirme durumunu ve çizim sırasını yönetir. Küçük numaralar önce, büyük numaralar üstte çizilir." },
    { "ara", "يتحكم في تفعيل طبقة التراكب هذه وترتيب عرضها. تُرسم الأرقام الأصغر أولاً وتظهر الأرقام الأكبر في الأعلى." }
};

// "语言与本地化" 区块标题的多语言表
// Localized titles of the "Language & Localization" section
const LangText kSelfSecLocalization[] = {
    { "eng", "Language & Localization" }, { "zho-cn", "语言与本地化" }, { "zho-tw", "語言與本地化" },
    { "kor", "언어 및 현지화" }, { "jpn", "言語とローカライズ" }, { "ger", "Sprache & Lokalisierung" },
    { "fre", "Langue et localisation" }, { "spa-es", "Idioma y localización" }, { "spa-mx", "Idioma y localización" },
    { "por-br", "Idioma e localização" }, { "rus", "Язык и локализация" }, { "ita", "Lingua e localizzazione" },
    { "pol", "Język i lokalizacja" }, { "tur", "Dil ve Yerelleştirme" }, { "ara", "اللغة والتعريب" }
};

// "菜单快捷键" 区块标题的多语言表
// Localized titles of the "Menu Hotkeys" section
const LangText kSelfSecInput[] = {
    { "eng", "Menu Hotkeys" }, { "zho-cn", "菜单快捷键" }, { "zho-tw", "選單快速鍵" },
    { "kor", "메뉴 단축키" }, { "jpn", "メニューショートカット" }, { "ger", "Menü-Tastenkürzel" },
    { "fre", "Raccourcis du menu" }, { "spa-es", "Atajos del menú" }, { "spa-mx", "Atajos del menú" },
    { "por-br", "Atalhos do menu" }, { "rus", "Горячие клавиши меню" }, { "ita", "Scorciatoie del menu" },
    { "pol", "Skróty menu" }, { "tur", "Menü Kısayolları" }, { "ara", "اختصارات القائمة" }
};

// "配置与保存" 区块标题的多语言表
// Localized titles of the "Configuration & Saving" section
const LangText kSelfSecPersistence[] = {
    { "eng", "Configuration & Saving" }, { "zho-cn", "配置与保存" }, { "zho-tw", "設定與儲存" },
    { "kor", "구성 및 저장" }, { "jpn", "設定と保存" }, { "ger", "Konfiguration & Speichern" },
    { "fre", "Configuration et sauvegarde" }, { "spa-es", "Configuración y guardado" }, { "spa-mx", "Configuración y guardado" },
    { "por-br", "Configuração e salvamento" }, { "rus", "Конфигурация и сохранение" }, { "ita", "Configurazione e salvataggio" },
    { "pol", "Konfiguracja i zapis" }, { "tur", "Yapılandırma ve Kaydetme" }, { "ara", "التكوين والحفظ" }
};

// "测试与辅助" 区块标题的多语言表
// Localized titles of the "Testing & Accessibility" section
const LangText kSelfSecTesting[] = {
    { "eng", "Testing & Accessibility" }, { "zho-cn", "测试与辅助" }, { "zho-tw", "測試與輔助" },
    { "kor", "테스트 및 접근성" }, { "jpn", "テストと補助" }, { "ger", "Tests & Barrierefreiheit" },
    { "fre", "Tests et accessibilité" }, { "spa-es", "Pruebas y accesibilidad" }, { "spa-mx", "Pruebas y accesibilidad" },
    { "por-br", "Testes e acessibilidade" }, { "rus", "Тестирование и доступность" }, { "ita", "Test e accessibilità" },
    { "pol", "Testy i dostępność" }, { "tur", "Test ve Erişilebilirlik" }, { "ara", "الاختبار وإمكانية الوصول" }
};

// "强制显示手柄界面" 设置项标题与描述的多语言表
// Localized title and description of the "Force Gamepad UI" setting item
const LangText kSelfForcePadTitle[] = {
    { "eng", "Force Gamepad UI" }, { "zho-cn", "强制显示手柄界面" }, { "zho-tw", "強制顯示手把介面" },
    { "kor", "게임패드 UI 강제 표시" }, { "jpn", "コントローラーUIを強制表示" }, { "ger", "Gamepad-UI erzwingen" },
    { "fre", "Forcer l'interface manette" }, { "spa-es", "Forzar interfaz de mando" }, { "spa-mx", "Forzar interfaz de control" },
    { "por-br", "Forçar interface de controle" }, { "rus", "Принудительный UI геймпада" }, { "ita", "Forza UI gamepad" },
    { "pol", "Wymuś interfejs pada" }, { "tur", "Oyun Kolu Arayüzünü Zorla" }, { "ara", "فرض واجهة ذراع التحكم" }
};

const LangText kSelfForcePadDesc[] = {
    { "eng", "Forces the menu to display gamepad button prompts, tab triggers, and the on-screen virtual keyboard even when using keyboard and mouse." },
    { "zho-cn", "即使当前使用键鼠操作，也强制菜单显示手柄按键图标、页签扳机提示，并在编辑文本时自动弹出手柄虚拟键盘。" },
    { "zho-tw", "即使目前使用鍵鼠操作，也強制選單顯示手把按鍵圖示、分頁扳機提示，並在編輯文字時自動彈出手把虛擬鍵盤。" },
    { "kor", "키보드/마우스 사용 중에도 메뉴에 게임패드 버튼 안내, 탭 트리거 및 가상 키보드를 강제로 표시합니다." },
    { "jpn", "キーボード・マウス使用時でもコントローラーのボタン表示やタブ切替ガイド、仮想キーボードを強制表示します。" },
    { "ger", "Erzwingt Gamepad-Tastenhinweise, Tab-Trigger und die virtuelle Tastatur auch bei Verwendung von Tastatur und Maus." },
    { "fre", "Force l'affichage des icônes manette, des gâchettes d'onglets et du clavier virtuel même au clavier/souris." },
    { "spa-es", "Fuerza los iconos de mando, gatillos de pestañas y teclado virtual incluso con teclado y ratón." },
    { "spa-mx", "Fuerza los íconos de control, gatillos de pestañas y teclado virtual incluso con teclado y ratón." },
    { "por-br", "Força a exibição de ícones de controle, gatilhos de abas e teclado virtual mesmo usando teclado e mouse." },
    { "rus", "Принудительно отображает значки геймпада, триггеры вкладок и виртуальную клавиатуру даже при использовании клавиатуры и мыши." },
    { "ita", "Forza la visualizzazione delle icone gamepad, dei grilletti scheda e della tastiera virtuale anche con tastiera e mouse." },
    { "pol", "Wymusza wyświetlanie ikon pada, spustów zakładek i klawiatury ekranowej nawet przy użyciu klawiatury i myszy." },
    { "tur", "Klavye ve fare kullanırken bile oyun kolu simgelerini, sekme tetiklerini ve sanal klavyeyi zorla gösterir." },
    { "ara", "يفرض عرض أيقونات ذراع التحكم ولوحة المفاتيح الافتراضية حتى عند استخدام لوحة المفاتيح والفأرة." }
};

// 虚拟键盘独立开关不改变当前输入设备或按键提示。
// The independent virtual keyboard toggle preserves the current input device and prompts.
const LangText kSelfForceKeyboardTitle[] = {
    { "eng", "Always Show Virtual Keyboard" }, { "zho-cn", "强制开启虚拟键盘" }, { "zho-tw", "強制開啟虛擬鍵盤" },
    { "kor", "가상 키보드 항상 표시" }, { "jpn", "仮想キーボードを常に表示" }
};
const LangText kSelfForceKeyboardDesc[] = {
    { "eng", "Show the docked virtual keyboard whenever a text field is focused, including mouse mode. The page resizes above it." },
    { "zho-cn", "编辑文本时自动显示底部虚拟键盘，支持鼠标点击和手柄操作；页面自动缩小以避让键盘。" },
    { "zho-tw", "編輯文字時自動顯示底部虛擬鍵盤，支援滑鼠與手把操作；頁面自動縮小以避讓鍵盤。" }
};

// "虚拟手柄测试面板" 设置项标题与描述的多语言表
// Localized title and description of the "Virtual Gamepad Test Panel" setting item
const LangText kSelfVirtualPadTitle[] = {
    { "eng", "Virtual Gamepad Test Panel" }, { "zho-cn", "虚拟手柄测试面板" }, { "zho-tw", "虛擬手把測試面板" },
    { "kor", "가상 게임패드 테스트 패널" }, { "jpn", "仮想コントローラーテストパネル" }, { "ger", "Virtuelles Gamepad-Testfeld" },
    { "fre", "Panneau de test manette virtuelle" }, { "spa-es", "Panel de prueba de mando virtual" }, { "spa-mx", "Panel de prueba de control virtual" },
    { "por-br", "Painel de teste de controle virtual" }, { "rus", "Тестовая панель виртуального геймпада" }, { "ita", "Pannello test gamepad virtuale" },
    { "pol", "Panel testowy wirtualnego pada" }, { "tur", "Sanal Oyun Kolu Test Paneli" }, { "ara", "لوحة اختبار ذراع التحكم الافتراضية" }
};

const LangText kSelfVirtualPadDesc[] = {
    { "eng", "Shows a clickable on-screen gamepad overlay while the menu is open so you can simulate D-pad, A/B/X/Y, LT/RT, and Start inputs with the mouse." },
    { "zho-cn", "在菜单打开时显示一个可点击的虚拟手柄测试叠加层，方便直接用鼠标模拟十字键、A/B/X/Y、LT/RT 与 Start 按键来测试手柄交互。" },
    { "zho-tw", "在選單開啟時顯示一個可點擊的虛擬手把測試疊加層，方便直接用滑鼠模擬十字鍵、A/B/X/Y、LT/RT 與 Start 按鍵來測試手把互動。" },
    { "kor", "메뉴가 열려 있을 때 클릭 가능한 가상 게임패드 오버레이를 표시하여 마우스로 패드 입력을 테스트할 수 있습니다." },
    { "jpn", "メニュー表示中にクリック可能な仮想コントローラーを重ね表示し、マウスでコントローラー操作をテストできます。" },
    { "ger", "Zeigt bei geöffnetem Menü ein anklickbares virtuelles Gamepad-Overlay zum Testen von Steuerkreuz, A/B/X/Y, LT/RT und Start per Maus." },
    { "fre", "Affiche une manette virtuelle cliquable lorsque le menu est ouvert pour simuler les boutons à la souris." },
    { "spa-es", "Muestra una superposición de mando virtual clicable mientras el menú está abierto para simular entradas con el ratón." },
    { "spa-mx", "Muestra una superposición de control virtual clicable mientras el menú está abierto para simular entradas con el ratón." },
    { "por-br", "Exibe um controle virtual clicável enquanto o menu está aberto para simular entradas de controle com o mouse." },
    { "rus", "Показывает кликабельный оверлей виртуального геймпада при открытом меню для тестирования управления мышью." },
    { "ita", "Mostra un gamepad virtuale cliccabile quando il menu è aperto per simulare gli input del controller con il mouse." },
    { "pol", "Wyświetla klikalną nakładkę wirtualnego pada przy otwartym menu, umożliwiając testowanie sterowania myszą." },
    { "tur", "Menü açıkken fareyle oyun kolu girişlerini simüle etmek için tıklanabilir sanal oyun kolu paneli gösterir." },
    { "ara", "يعرض طبقة ذراع تحكم افتراضية قابلة للنقر أثناء فتح القائمة لمحاكاة أزرار التحكم بالفأرة." }
};

// "开源许可" 区块标题的多语言表
// Localized titles of the "Open Source Licenses" section
const LangText kSelfSecLicenses[] = {
    { "eng", "Open Source Licenses" }, { "zho-cn", "开源许可" }, { "zho-tw", "開源許可" },
    { "kor", "오픈 소스 라이선스" }, { "jpn", "オープンソースライセンス" }, { "ger", "Open-Source-Lizenzen" },
    { "fre", "Licences open source" }, { "spa-es", "Licencias de código abierto" }, { "spa-mx", "Licencias de código abierto" },
    { "por-br", "Licenças de código aberto" }, { "rus", "Лицензии с открытым исходным кодом" }, { "ita", "Licenze open source" },
    { "pol", "Licencje open source" }, { "tur", "Açık Kaynak Lisansları" }, { "ara", "تراخيص مفتوحة المصدر" }
};

// "界面语言" 设置项标题的多语言表
// Localized titles of the "UI Language" setting item
const LangText kSelfLangTitle[] = {
    { "eng", "UI Language" }, { "zho-cn", "界面语言" }, { "zho-tw", "介面語言" },
    { "kor", "UI 언어" }, { "jpn", "UI言語" }, { "ger", "UI-Sprache" },
    { "fre", "Langue de l'interface" }, { "spa-es", "Idioma de la interfaz" }, { "spa-mx", "Idioma de la interfaz" },
    { "por-br", "Idioma da interface" }, { "rus", "Язык интерфейса" }, { "ita", "Lingua dell'interfaccia" },
    { "pol", "Język interfejsu" }, { "tur", "Arayüz Dili" }, { "ara", "لغة الواجهة" }
};

// "界面语言" 设置项描述的多语言表
// Localized descriptions of the "UI Language" setting item
const LangText kSelfLangDesc[] = {
    { "eng", "Selects the display language for Mod Menu. Automatic mode follows the game language and uses the system language if it cannot be detected." },
    { "zho-cn", "选择模组菜单的显示语言。自动模式优先跟随游戏语言，无法读取时使用系统语言。" },
    { "zho-tw", "選擇模組選單的顯示語言。自動模式優先跟隨遊戲語言，無法讀取時使用系統語言。" },
    { "kor", "모드 메뉴 표시 언어를 선택합니다. 자동 모드는 게임 언어를 우선 사용하며, 감지할 수 없으면 시스템 언어를 사용합니다." },
    { "jpn", "MODメニューの表示言語を選択します。自動モードはゲームの言語を優先し、取得できない場合はシステムの言語を使用します。" },
    { "ger", "Wählt die Anzeigesprache für das Mod-Menü. Der automatische Modus verwendet vorrangig die Spielsprache. Kann diese nicht erkannt werden, wird die Systemsprache verwendet." },
    { "fre", "Sélectionne la langue d'affichage du menu des mods. Le mode automatique utilise en priorité la langue du jeu, puis celle du système si elle ne peut pas être détectée." },
    { "spa-es", "Selecciona el idioma del menú de mods. El modo automático usa primero el idioma del juego y, si no puede detectarlo, usa el idioma del sistema." },
    { "spa-mx", "Selecciona el idioma del menú de mods. El modo automático usa primero el idioma del juego y, si no puede detectarlo, usa el idioma del sistema." },
    { "por-br", "Seleciona o idioma de exibição do menu de mods. O modo automático prioriza o idioma do jogo e usa o idioma do sistema se não conseguir detectá-lo." },
    { "rus", "Выбирает язык отображения меню модов. В автоматическом режиме используется язык игры, а если его не удаётся определить — язык системы." },
    { "ita", "Seleziona la lingua del menu mod. La modalità automatica usa prima la lingua del gioco e, se non riesce a rilevarla, usa la lingua del sistema." },
    { "pol", "Wybiera język wyświetlania menu modów. Tryb automatyczny używa w pierwszej kolejności języka gry, a jeśli nie można go wykryć, używa języka systemu." },
    { "tur", "Mod menüsü görüntüleme dilini seçer. Otomatik mod öncelikle oyun dilini kullanır; algılanamazsa sistem dilini kullanır." },
    { "ara", "يختار لغة عرض قائمة التعديلات. يستخدم الوضع التلقائي لغة اللعبة أولاً، وإذا تعذر اكتشافها يستخدم لغة النظام." }
};

// 键盘开关热键设置项标题的多语言表
// Localized titles of the keyboard toggle-key setting item
const LangText kSelfToggleKeyTitle[] = {
    { "eng", "Keyboard Toggle Key" }, { "zho-cn", "键盘开关热键" }, { "zho-tw", "鍵盤開關熱鍵" },
    { "kor", "키보드 전환 키" }, { "jpn", "キーボード切替キー" }, { "ger", "Tastatur-Umschalttaste" },
    { "fre", "Touche d'ouverture (Clavier)" }, { "spa-es", "Tecla de apertura (Teclado)" }, { "spa-mx", "Tecla de apertura (Teclado)" },
    { "por-br", "Tecla de atalho (Teclado)" }, { "rus", "Клавиша открытия (Клавиатура)" }, { "ita", "Tasto apertura (Tastiera)" },
    { "pol", "Klawisz przełączania (Klawiatura)" }, { "tur", "Klavye Açma/Kapama Tuşu" }, { "ara", "مفتاح التبديل (لوحة المفاتيح)" }
};

// 键盘开关热键设置项描述的多语言表
// Localized descriptions of the keyboard toggle-key setting item
const LangText kSelfToggleKeyDesc[] = {
    { "eng", "Keyboard key or combination used to open and close Crimson Mod Menu in-game." },
    { "zho-cn", "在游戏中打开或关闭 Crimson Mod Menu 的键盘按键或组合键。" },
    { "zho-tw", "在遊戲中開啟或關閉 Crimson Mod Menu 的鍵盤按鍵或組合鍵。" },
    { "kor", "게임 내에서 Crimson Mod Menu를 열고 닫는 키보드 키 또는 조합입니다." },
    { "jpn", "ゲーム内で Crimson Mod Menu を開閉するキーボードキーまたは組み合わせです。" },
    { "ger", "Tastaturtaste oder -kombination zum Öffnen und Schließen des Mod-Menüs im Spiel." },
    { "fre", "Touche ou combinaison clavier pour ouvrir et fermer le menu des mods en jeu." },
    { "spa-es", "Tecla o combinación de teclado para abrir y cerrar el menú de mods en el juego." },
    { "spa-mx", "Tecla o combinación de teclado para abrir y cerrar el menú de mods en el juego." },
    { "por-br", "Tecla ou combinação de teclado para abrir e fechar o menu de mods no jogo." },
    { "rus", "Клавиша или комбинация клавиатуры для открытия и закрытия меню модов в игре." },
    { "ita", "Tasto o combinazione da tastiera per aprire e chiudere il menu mod in gioco." },
    { "pol", "Klawisz lub kombinacja klawiszy do otwierania i zamykania menu modów w grze." },
    { "tur", "Oyun içinde Crimson Mod Menu'yü açıp kapatmak için kullanılan klavye tuşu veya kombinasyonu." },
    { "ara", "مفتاح أو تركيبة لوحة المفاتيح لفتح وإغلاق قائمة التعديلات داخل اللعبة." }
};

// 手柄开关组合键设置项标题的多语言表
// Localized titles of the gamepad toggle-combo setting item
const LangText kSelfPadToggleTitle[] = {
    { "eng", "Gamepad Toggle Combo" }, { "zho-cn", "手柄开关组合键" }, { "zho-tw", "手把開關組合鍵" },
    { "kor", "게임패드 전환 조합" }, { "jpn", "コントローラー切替操作" }, { "ger", "Gamepad-Kombination" },
    { "fre", "Combinaison manette" }, { "spa-es", "Combinación de mando" }, { "spa-mx", "Combinación de control" },
    { "por-br", "Combinação no controle" }, { "rus", "Комбинация геймпада" }, { "ita", "Combinazione gamepad" },
    { "pol", "Kombinacja na padzie" }, { "tur", "Oyun Kolu Kombinasyonu" }, { "ara", "تركيبة ذراع التحكم" }
};

// 手柄图标风格设置项的多语言名称与说明。
// Localized names and descriptions for the gamepad icon style setting.
const LangText kSelfPadStyleTitle[] = {
    {"eng", "Gamepad Icon Style"}, {"zho-cn", "手柄图标风格"}, {"zho-tw", "手把圖示風格"},
    {"kor", "게임패드 아이콘 스타일"}, {"jpn", "コントローラーアイコン"}, {"ger", "Gamepad-Symbole"},
    {"fre", "Style des icônes de manette"}, {"spa-es", "Iconos del mando"}, {"spa-mx", "Iconos del control"},
    {"por-br", "Ícones do controle"}, {"rus", "Значки геймпада"}, {"ita", "Icone del controller"},
    {"pol", "Ikony kontrolera"}, {"tur", "Oyun Kolu Simgeleri"}, {"ara", "نمط رموز وحدة التحكم"}
};
const LangText kSelfPadStyleDesc[] = {
    {"eng", "Choose Xbox or PlayStation button icons for the mod menu. Button bindings stay the same."},
    {"zho-cn", "选择模组菜单使用的 Xbox 或 PlayStation 按键图标，不改变按键绑定。"},
    {"zho-tw", "選擇模組選單使用的 Xbox 或 PlayStation 按鍵圖示，不變更按鍵綁定。"},
    {"kor", "모드 메뉴에서 Xbox 또는 PlayStation 버튼 아이콘을 선택합니다. 버튼 설정은 유지됩니다."},
    {"jpn", "MODメニューのボタンアイコンを Xbox または PlayStation に切り替えます。割り当ては変わりません。"},
    {"ger", "Xbox- oder PlayStation-Symbole im Mod-Menü anzeigen. Die Tastenbelegung bleibt gleich."},
    {"fre", "Choisir les icônes Xbox ou PlayStation dans le menu des mods sans modifier les commandes."},
    {"spa-es", "Elige iconos de Xbox o PlayStation para el menú de mods sin cambiar las asignaciones."},
    {"spa-mx", "Elige iconos de Xbox o PlayStation para el menú de mods sin cambiar las asignaciones."},
    {"por-br", "Escolha ícones Xbox ou PlayStation no menu de mods sem alterar os comandos."},
    {"rus", "Выберите значки Xbox или PlayStation в меню модов. Назначения кнопок не меняются."},
    {"ita", "Scegli le icone Xbox o PlayStation nel menu delle mod senza cambiare i comandi."},
    {"pol", "Wybierz ikony Xbox lub PlayStation w menu modów bez zmiany przypisania przycisków."},
    {"tur", "Mod menüsünde Xbox veya PlayStation simgelerini seçin. Tuş atamaları değişmez."},
    {"ara", "اختر رموز أزرار Xbox أو PlayStation لقائمة التعديلات دون تغيير تعيينات الأزرار."}
};

// 手柄开关组合键设置项描述的多语言表
// Localized descriptions of the gamepad toggle-combo setting item
const LangText kSelfPadToggleDesc[] = {
    { "eng", "Controller button combination used to open and close Crimson Mod Menu in-game." },
    { "zho-cn", "在游戏中打开或关闭 Crimson Mod Menu 的手柄按键组合。" },
    { "zho-tw", "在遊戲中開啟或關閉 Crimson Mod Menu 的手把按鍵組合。" },
    { "kor", "게임 내에서 Crimson Mod Menu를 열고 닫는 게임패드 버튼 조합입니다." },
    { "jpn", "ゲーム内で Crimson Mod Menu を開閉するコントローラーのボタン組み合わせです。" },
    { "ger", "Controller-Tastenkombination zum Öffnen und Schließen des Mod-Menüs im Spiel." },
    { "fre", "Combinaison de boutons manette pour ouvrir et fermer le menu des mods en jeu." },
    { "spa-es", "Combinación de botones del mando para abrir y cerrar el menú de mods en el juego." },
    { "spa-mx", "Combinación de botones del control para abrir y cerrar el menú de mods en el juego." },
    { "por-br", "Combinação de botões do controle para abrir e fechar o menu de mods no jogo." },
    { "rus", "Комбинация кнопок геймпада для открытия и закрытия меню модов в игре." },
    { "ita", "Combinazione di pulsanti del gamepad per aprire e chiudere il menu mod in gioco." },
    { "pol", "Kombinacja przycisków na padzie do otwierania i zamykania menu modów w grze." },
    { "tur", "Oyun içinde Crimson Mod Menu'yü açıp kapatmak için kullanılan oyun kolu kombinasyonu." },
    { "ara", "تركيبة أزرار ذراع التحكم لفتح وإغلاق قائمة التعديلات داخل اللعبة." }
};

// 轮盘快捷菜单设置区块与条目的多语言表
// Localized tables for the radial quick menu settings section and items
const LangText kSelfSecRadial[] = {
    { "eng", "Radial Quick Menu" }, { "zho-cn", "轮盘快捷菜单" }, { "zho-tw", "輪盤快捷選單" },
    { "kor", "원형 빠른 메뉴" }, { "jpn", "ラジアルクイックメニュー" }, { "ger", "Radiales Schnellmenü" },
    { "fre", "Menu radial rapide" }, { "spa-es", "Menú radial rápido" }, { "spa-mx", "Menú radial rápido" },
    { "por-br", "Menu radial rápido" }, { "rus", "Радиальное быстрое меню" }, { "ita", "Menu radiale rapido" },
    { "pol", "Szybkie menu kołowe" }, { "tur", "Dairesel Hızlı Menü" }, { "ara", "القائمة الدائرية السريعة" }
};
const LangText kSelfRadialEnabledTitle[] = {
    { "eng", "Enable Radial Quick Menu" }, { "zho-cn", "启用轮盘快捷菜单" }, { "zho-tw", "啟用輪盤快捷選單" },
    { "kor", "원형 빠른 메뉴 사용" }, { "jpn", "ラジアルクイックメニューを有効化" }, { "ger", "Radiales Schnellmenü aktivieren" },
    { "fre", "Activer le menu radial rapide" }, { "spa-es", "Activar menú radial rápido" }, { "spa-mx", "Activar menú radial rápido" },
    { "por-br", "Ativar menu radial rápido" }, { "rus", "Включить радиальное быстрое меню" }, { "ita", "Attiva menu radiale rapido" },
    { "pol", "Włącz szybkie menu kołowe" }, { "tur", "Dairesel Hızlı Menüyü Etkinleştir" }, { "ara", "تفعيل القائمة الدائرية السريعة" }
};
const LangText kSelfRadialEnabledDesc[] = {
    { "eng", "Hold the radial key in game to change mod settings from a wheel without opening the full menu." },
    { "zho-cn", "在游戏中按住轮盘键，即可通过轮盘修改模组设置，无需打开完整菜单。" },
    { "zho-tw", "在遊戲中按住輪盤鍵，即可透過輪盤修改模組設定，無需開啟完整選單。" },
    { "kor", "게임 중 원형 메뉴 키를 누르고 있으면 전체 메뉴를 열지 않고 휠에서 모드 설정을 변경할 수 있습니다." },
    { "jpn", "ゲーム中にラジアルキーを押し続けると、フルメニューを開かずにホイールからMOD設定を変更できます。" },
    { "ger", "Halte im Spiel die Radialtaste gedrückt, um Mod-Einstellungen über ein Rad zu ändern, ohne das ganze Menü zu öffnen." },
    { "fre", "Maintenez la touche radiale en jeu pour modifier les paramètres des mods depuis une roue, sans ouvrir le menu complet." },
    { "spa-es", "Mantén pulsada la tecla radial en el juego para cambiar ajustes de mods desde una rueda sin abrir el menú completo." },
    { "spa-mx", "Mantén presionada la tecla radial en el juego para cambiar ajustes de mods desde una rueda sin abrir el menú completo." },
    { "por-br", "Segure a tecla radial no jogo para alterar configurações de mods em uma roda sem abrir o menu completo." },
    { "rus", "Удерживайте радиальную клавишу в игре, чтобы менять настройки модов на колесе, не открывая полное меню." },
    { "ita", "Tieni premuto il tasto radiale in gioco per modificare le impostazioni dei mod da una ruota senza aprire il menu completo." },
    { "pol", "Przytrzymaj klawisz menu kołowego w grze, aby zmieniać ustawienia modów na kole bez otwierania pełnego menu." },
    { "tur", "Tam menüyü açmadan mod ayarlarını bir çarktan değiştirmek için oyunda dairesel menü tuşunu basılı tutun." },
    { "ara", "اضغط مع الاستمرار على مفتاح القائمة الدائرية داخل اللعبة لتغيير إعدادات التعديلات من عجلة دون فتح القائمة الكاملة." }
};
const LangText kSelfRadialKeyTitle[] = {
    { "eng", "Radial Key (Keyboard)" }, { "zho-cn", "轮盘键（键盘）" }, { "zho-tw", "輪盤鍵（鍵盤）" },
    { "kor", "원형 메뉴 키 (키보드)" }, { "jpn", "ラジアルキー（キーボード）" }, { "ger", "Radialtaste (Tastatur)" },
    { "fre", "Touche radiale (Clavier)" }, { "spa-es", "Tecla radial (Teclado)" }, { "spa-mx", "Tecla radial (Teclado)" },
    { "por-br", "Tecla radial (Teclado)" }, { "rus", "Радиальная клавиша (Клавиатура)" }, { "ita", "Tasto radiale (Tastiera)" },
    { "pol", "Klawisz menu kołowego (Klawiatura)" }, { "tur", "Dairesel Menü Tuşu (Klavye)" }, { "ara", "مفتاح القائمة الدائرية (لوحة المفاتيح)" }
};
const LangText kSelfRadialKeyDesc[] = {
    { "eng", "Hold to show the radial quick menu; release on a mod to open its settings ring. Must differ from the menu toggle key." },
    { "zho-cn", "按住显示轮盘快捷菜单，在模组上松开即可打开其设置轮盘。不能与菜单开关键相同。" },
    { "zho-tw", "按住顯示輪盤快捷選單，在模組上放開即可開啟其設定輪盤。不能與選單開關鍵相同。" },
    { "kor", "누르고 있으면 원형 빠른 메뉴가 표시되고, 모드에서 놓으면 해당 설정 링이 열립니다. 메뉴 전환 키와 달라야 합니다." },
    { "jpn", "押し続けるとラジアルクイックメニューを表示し、MODの上で離すとその設定リングを開きます。メニュー切替キーとは別のキーにしてください。" },
    { "ger", "Gedrückt halten zeigt das radiale Schnellmenü; über einem Mod loslassen öffnet dessen Einstellungsring. Muss sich von der Menütaste unterscheiden." },
    { "fre", "Maintenir pour afficher le menu radial ; relâcher sur un mod ouvre son anneau de paramètres. Doit différer de la touche du menu." },
    { "spa-es", "Mantén para mostrar el menú radial; suelta sobre un mod para abrir su anillo de ajustes. Debe ser distinta de la tecla del menú." },
    { "spa-mx", "Mantén para mostrar el menú radial; suelta sobre un mod para abrir su anillo de ajustes. Debe ser distinta de la tecla del menú." },
    { "por-br", "Segure para mostrar o menu radial; solte sobre um mod para abrir seu anel de configurações. Deve ser diferente da tecla do menu." },
    { "rus", "Удерживайте, чтобы показать радиальное меню; отпустите на моде, чтобы открыть кольцо его настроек. Должна отличаться от клавиши меню." },
    { "ita", "Tieni premuto per mostrare il menu radiale; rilascia su un mod per aprirne l'anello delle impostazioni. Deve essere diverso dal tasto del menu." },
    { "pol", "Przytrzymaj, aby wyświetlić menu kołowe; puść na modzie, aby otworzyć jego pierścień ustawień. Musi różnić się od klawisza menu." },
    { "tur", "Dairesel menüyü göstermek için basılı tutun; bir modun üzerinde bırakınca ayar halkası açılır. Menü tuşundan farklı olmalıdır." },
    { "ara", "اضغط مع الاستمرار لإظهار القائمة الدائرية، وأفلت فوق تعديل لفتح حلقة إعداداته. يجب أن يختلف عن مفتاح القائمة." }
};
const LangText kSelfRadialPadTitle[] = {
    { "eng", "Radial Combo (Gamepad)" }, { "zho-cn", "轮盘组合键（手柄）" }, { "zho-tw", "輪盤組合鍵（手把）" },
    { "kor", "원형 메뉴 조합 (게임패드)" }, { "jpn", "ラジアル操作（コントローラー）" }, { "ger", "Radial-Kombination (Gamepad)" },
    { "fre", "Combinaison radiale (Manette)" }, { "spa-es", "Combinación radial (Mando)" }, { "spa-mx", "Combinación radial (Control)" },
    { "por-br", "Combinação radial (Controle)" }, { "rus", "Радиальная комбинация (Геймпад)" }, { "ita", "Combinazione radiale (Gamepad)" },
    { "pol", "Kombinacja menu kołowego (Pad)" }, { "tur", "Dairesel Menü Kombinasyonu (Oyun Kolu)" }, { "ara", "تركيبة القائمة الدائرية (ذراع التحكم)" }
};
const LangText kSelfRadialPadDesc[] = {
    { "eng", "Hold this controller combination to show the radial quick menu; aim with a stick. Must differ from the menu toggle combo." },
    { "zho-cn", "按住该手柄组合显示轮盘快捷菜单，用摇杆选择方向。不能与菜单开关组合相同。" },
    { "zho-tw", "按住該手把組合顯示輪盤快捷選單，用搖桿選擇方向。不能與選單開關組合相同。" },
    { "kor", "이 컨트롤러 조합을 누르고 있으면 원형 빠른 메뉴가 표시되며 스틱으로 방향을 선택합니다. 메뉴 전환 조합과 달라야 합니다." },
    { "jpn", "このボタンの組み合わせを押し続けるとラジアルクイックメニューを表示し、スティックで方向を選びます。メニュー切替操作とは別にしてください。" },
    { "ger", "Diese Controller-Kombination halten, um das radiale Schnellmenü zu zeigen; mit einem Stick zielen. Muss sich von der Menü-Kombination unterscheiden." },
    { "fre", "Maintenez cette combinaison pour afficher le menu radial ; visez avec un stick. Doit différer de la combinaison du menu." },
    { "spa-es", "Mantén esta combinación del mando para mostrar el menú radial; apunta con un stick. Debe ser distinta de la combinación del menú." },
    { "spa-mx", "Mantén esta combinación del control para mostrar el menú radial; apunta con una palanca. Debe ser distinta de la combinación del menú." },
    { "por-br", "Segure esta combinação do controle para mostrar o menu radial; mire com um analógico. Deve ser diferente da combinação do menu." },
    { "rus", "Удерживайте эту комбинацию геймпада, чтобы показать радиальное меню; выбирайте стиком. Должна отличаться от комбинации меню." },
    { "ita", "Tieni premuta questa combinazione per mostrare il menu radiale; mira con una levetta. Deve essere diversa dalla combinazione del menu." },
    { "pol", "Przytrzymaj tę kombinację, aby wyświetlić menu kołowe; celuj gałką. Musi różnić się od kombinacji menu." },
    { "tur", "Dairesel menüyü göstermek için bu kombinasyonu basılı tutun; çubukla yön seçin. Menü kombinasyonundan farklı olmalıdır." },
    { "ara", "اضغط مع الاستمرار على هذه التركيبة لإظهار القائمة الدائرية ووجّه بالعصا. يجب أن تختلف عن تركيبة القائمة." }
};

// "修改时自动保存" 设置项标题的多语言表
// Localized titles of the "Auto-Save on Change" setting item
const LangText kSelfAutoSaveTitle[] = {
    { "eng", "Auto-Save on Change" }, { "zho-cn", "修改时自动保存" }, { "zho-tw", "修改時自動儲存" },
    { "kor", "변경 시 자동 저장" }, { "jpn", "変更時に自動保存" }, { "ger", "Bei Änderung automatisch speichern" },
    { "fre", "Sauvegarde auto. à la modification" }, { "spa-es", "Guardado automático al cambiar" }, { "spa-mx", "Guardado automático al cambiar" },
    { "por-br", "Salvar automaticamente ao alterar" }, { "rus", "Автосохранение при изменении" }, { "ita", "Salvataggio automatico alle modifiche" },
    { "pol", "Autozapis przy zmianie" }, { "tur", "Değişiklikte Otomatik Kaydet" }, { "ara", "الحفظ التلقائي عند التغيير" }
};

// "修改时自动保存" 设置项描述的多语言表
// Localized descriptions of the "Auto-Save on Change" setting item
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

// "关于" 页各字段标签的多语言表结构
// Localized label-table structure for the fields of the "About" page
struct AboutLabels {
    const char* lang;
    const char* version;
    const char* author;
    const char* language;
    const char* mods_loaded;
    const char* config_file;
    const char* session_log;
};

// "关于" 页字段标签的多语言表，首行为英语回退项
// Localized label table for the "About" page fields; the first row is the English fallback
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

// 按用户要求署名图标作者，所有菜单语言均保留 Ahplla 的原始拼写。
// Credit the icon artist as requested, preserving Ahplla's original spelling in every menu language.
const LangText kSelfIconCredit[] = {
    { "eng", "Thanks to Ahplla for drawing the Crimson Mod Menu icon." },
    { "zho-cn", "感谢 Ahplla 绘制 Crimson Mod Menu 图标。" },
    { "zho-tw", "感謝 Ahplla 繪製 Crimson Mod Menu 圖示。" },
    { "kor", "Crimson Mod Menu 아이콘을 그려 주신 Ahplla님께 감사드립니다." },
    { "jpn", "Crimson Mod Menu のアイコンを描いてくださった Ahplla さんに感謝します。" },
    { "ger", "Danke an Ahplla für die Gestaltung des Crimson Mod Menu-Symbols." },
    { "fre", "Merci à Ahplla pour la création de l’icône de Crimson Mod Menu." },
    { "spa-es", "Gracias a Ahplla por dibujar el icono de Crimson Mod Menu." },
    { "spa-mx", "Gracias a Ahplla por dibujar el icono de Crimson Mod Menu." },
    { "por-br", "Agradecimentos a Ahplla por desenhar o ícone do Crimson Mod Menu." },
    { "rus", "Спасибо Ahplla за создание значка Crimson Mod Menu." },
    { "ita", "Grazie ad Ahplla per aver disegnato l’icona di Crimson Mod Menu." },
    { "pol", "Podziękowania dla Ahplla za narysowanie ikony Crimson Mod Menu." },
    { "tur", "Crimson Mod Menu simgesini çizdiği için Ahplla’ya teşekkürler." },
    { "ara", "شكرًا لـ Ahplla على رسم أيقونة Crimson Mod Menu." }
};

// 按语言代码挑选关于页标签；缺省回退到首行（英语）
// Pick About-page labels by language code, falling back to the first row (English) when empty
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

// 把配置中的键盘 / 手柄开关热键同步到叠加层输入系统
// Sync the keyboard/gamepad toggle hotkeys from the config into the overlay input system
void SyncInputBindingsFromConfig(const cmm::HostConfig& cfg) {
    cmm::OverlayInput::Instance().SetToggleBindings(cfg.toggle_key, cfg.gamepad_toggle);
    // 关闭轮盘时清空其绑定，触发键不再被吞掉。
    // Disabling the radial clears its bindings so the trigger key is no longer swallowed.
    cmm::OverlayInput::Instance().SetRadialBindings(cfg.radial_enabled ? cfg.radial_key : std::string(),
                                                    cfg.radial_enabled ? cfg.radial_gamepad : std::string());
}

// 应用自身界面语言索引：夹取到合法范围后设置语言覆盖，并写回配置
// Apply the self UI language index: clamp it into the valid range, set the language override and persist it to the config
void ApplySelfLanguageIndex(int idx) {
    const auto& langs = cmm::I18nManager::GetSupportedLanguages();
    // 夹取到 [0, 语言数量-1]，防止索引越界
    // Clamp to [0, lang_count - 1] to prevent out-of-bounds access
    g_self_lang_index = std::clamp(idx, 0, static_cast<int>(langs.size()) - 1);
    const char* code = langs[static_cast<std::size_t>(g_self_lang_index)].code;
    cmm::I18nManager::Instance().SetManualLanguageOverride(code);
    cmm::HostConfigStore::Instance().UpdateLanguageOverride(code);
}

// 宿主回调：返回固定模组名称与本地化描述
// Host callback: return the fixed mod name and localized description
int SelfGetModInfo(const char* lang_code, CrimsonModInfo* out_info, void*) {
    if (!out_info) return 0;
    out_info->mod_name = kSelfModName;
    out_info->mod_description = PickByLang(lang_code, kSelfModDesc, std::size(kSelfModDesc), kSelfModDesc[0].text);
    return 1;
}

// 宿主回调：返回固定的 "General"、"Overlays" 与 "About" 三个标签
// Host callback: return the three fixed tabs "General", "Overlays" and "About"
int SelfGetTabs(const char* lang_code, CrimsonModTabList* out_tabs, void*) {
    if (!out_tabs) return 0;
    // thread_local 静态缓冲：地址稳定，可以安全地返回给宿主持有
    // thread_local static buffer: stable address, safe to hand to the host for retention
    static thread_local CrimsonModTabDescriptor s_tabs[3];
    s_tabs[0] = { "General",  PickByLang(lang_code, kSelfTabGeneral,  std::size(kSelfTabGeneral),  "General") };
    s_tabs[1] = { "Overlays", PickByLang(lang_code, kSelfTabOverlays, std::size(kSelfTabOverlays), "Overlays") };
    s_tabs[2] = { "About",    PickByLang(lang_code, kSelfTabAbout,    std::size(kSelfTabAbout),    "About") };
    out_tabs->tabs = s_tabs;
    out_tabs->tab_count = 3;
    return 1;
}

// 宿主回调：按标签键生成对应页面的设置区块内容
// Host callback: build the setting-section content for the requested tab key
int SelfGetTabContent(const char* tab_key, const char* lang_code, CrimsonModTabContent* out_content, void*) {
    if (!tab_key || !out_content) return 0;

    // "General" 页：语言下拉框 + 键盘/手柄开关热键 + 自动保存开关
    // "General" page: language dropdown + keyboard/gamepad toggle hotkeys + auto-save toggle
    if (std::strcmp(tab_key, "General") == 0) {
        // 静态 thread_local 缓冲：保证返回给宿主的指针在下次调用之前一直有效
        // static thread_local buffers: keep the pointers handed to the host valid until the next call
        static thread_local std::string s_auto_label;
        static thread_local std::array<const char*, 16> s_lang_names{};
        static thread_local std::string s_toggle_key;
        static thread_local std::string s_pad_toggle;
        static thread_local CrimsonModSettingItem s_loc_items[1];
        static thread_local CrimsonModSettingItem s_input_items[3];
        static thread_local std::string s_radial_key;
        static thread_local std::string s_radial_pad;
        static thread_local CrimsonModSettingItem s_radial_items[3];
        static thread_local CrimsonModSettingItem s_persist_items[2];
        static thread_local CrimsonModSettingItem s_test_items[3];
        static thread_local CrimsonModSection s_sections[5];

        const auto& langs = cmm::I18nManager::GetSupportedLanguages();
        // 下拉框第 0 项为“自动”：优先跟随游戏语言，无法读取时使用系统语言
        // Dropdown slot 0 is "Auto": follow the game language first, falling back to the system language if detection fails
        s_auto_label = cmm::I18nManager::Instance().GetTextForLanguage(
            lang_code ? lang_code : "", "cmm_lang_auto", "Auto");
        s_lang_names[0] = s_auto_label.c_str();
        // 其余项依次为各支持语言的母语名称
        // The remaining slots are the native names of the supported languages, in order
        for (std::size_t i = 1; i < langs.size(); ++i) {
            s_lang_names[i] = langs[i].native_name;
        }

        // 读取配置快照，用于填充当前热键与自动保存状态
        // Read a config snapshot to fill in the current hotkeys and the auto-save flag
        const auto cfg = cmm::HostConfigStore::Instance().GetSnapshot();
        s_toggle_key = cfg.toggle_key;
        s_pad_toggle = cfg.gamepad_toggle;

        // 语言选择下拉框（General.Language）
        // Language selector dropdown (General.Language)
        s_loc_items[0] = crimson::Item(
            CRIMSON_CONTROL_DROPDOWN,
            "General.Language",
            PickByLang(lang_code, kSelfLangTitle, std::size(kSelfLangTitle), "UI Language"),
            crimson::Value(0));
        s_loc_items[0].description = PickByLang(lang_code, kSelfLangDesc, std::size(kSelfLangDesc), kSelfLangDesc[0].text);
        s_loc_items[0].constraints.options = s_lang_names.data();
        s_loc_items[0].constraints.option_count = static_cast<uint32_t>(s_lang_names.size());
        s_loc_items[0].current_value = crimson::Value(g_self_lang_index);

        // 键盘开关热键使用可读名称，默认为 F5。
        // The keyboard toggle binding uses a readable name and defaults to F5.
        s_input_items[0] = crimson::Keybind(
            "General.ToggleKey",
            PickByLang(lang_code, kSelfToggleKeyTitle, std::size(kSelfToggleKeyTitle), "Keyboard Toggle Key"),
            "F5",
            PickByLang(lang_code, kSelfToggleKeyDesc, std::size(kSelfToggleKeyDesc), kSelfToggleKeyDesc[0].text));
        s_input_items[0].current_value = crimson::Value(s_toggle_key.c_str());

        // 手柄开关组合键使用逗号分隔名称，默认为 View + LB。
        // The gamepad toggle uses comma-separated names and defaults to View + LB.
        s_input_items[1] = crimson::GamepadBind(
            "General.GamepadToggle",
            PickByLang(lang_code, kSelfPadToggleTitle, std::size(kSelfPadToggleTitle), "Gamepad Toggle Combo"),
            "Back,LeftShoulder",
            PickByLang(lang_code, kSelfPadToggleDesc, std::size(kSelfPadToggleDesc), kSelfPadToggleDesc[0].text));
        s_input_items[1].current_value = crimson::Value(s_pad_toggle.c_str());

        // [GameHTML] settingsview.html:332-360 SettingEnumSlider；[GameCSS] cdcommon.css:148-188,262-296：独立枚举行选择原生图标风格。
        // [GameHTML] settingsview.html:332-360 SettingEnumSlider; [GameCSS] cdcommon.css:148-188,262-296: a separate enum row selects native icon style.
        static constexpr const char* kPadStyles[] = {"Xbox", "PlayStation"};
        s_input_items[2] = crimson::Dropdown("General.GamepadIconStyle",
            PickByLang(lang_code, kSelfPadStyleTitle, std::size(kSelfPadStyleTitle), kSelfPadStyleTitle[0].text),
            0, kPadStyles,
            PickByLang(lang_code, kSelfPadStyleDesc, std::size(kSelfPadStyleDesc), kSelfPadStyleDesc[0].text));
        s_input_items[2].current_value = crimson::Value(cfg.gamepad_icon_style == cmm::GamepadIconStyle::PlayStation ? 1 : 0);

        // 轮盘快捷菜单：开关、键盘按住键与手柄组合，与菜单开关键并列展示。
        // Radial quick menu: switch, keyboard hold key and pad combo, presented next to the menu toggle bindings.
        s_radial_key = cfg.radial_key;
        s_radial_pad = cfg.radial_gamepad;
        s_radial_items[0] = crimson::Toggle(
            "General.RadialEnabled",
            PickByLang(lang_code, kSelfRadialEnabledTitle, std::size(kSelfRadialEnabledTitle), kSelfRadialEnabledTitle[0].text),
            true,
            PickByLang(lang_code, kSelfRadialEnabledDesc, std::size(kSelfRadialEnabledDesc), kSelfRadialEnabledDesc[0].text));
        s_radial_items[0].current_value = crimson::Value(cfg.radial_enabled);
        s_radial_items[1] = crimson::Keybind(
            "General.RadialKey",
            PickByLang(lang_code, kSelfRadialKeyTitle, std::size(kSelfRadialKeyTitle), kSelfRadialKeyTitle[0].text),
            "F6",
            PickByLang(lang_code, kSelfRadialKeyDesc, std::size(kSelfRadialKeyDesc), kSelfRadialKeyDesc[0].text));
        s_radial_items[1].current_value = crimson::Value(s_radial_key.c_str());
        s_radial_items[2] = crimson::GamepadBind(
            "General.RadialGamepad",
            PickByLang(lang_code, kSelfRadialPadTitle, std::size(kSelfRadialPadTitle), kSelfRadialPadTitle[0].text),
            "LeftShoulder,RightShoulder",
            PickByLang(lang_code, kSelfRadialPadDesc, std::size(kSelfRadialPadDesc), kSelfRadialPadDesc[0].text));
        s_radial_items[2].current_value = crimson::Value(s_radial_pad.c_str());

        // 自动保存开关（General.AutoSave）
        // Auto-save toggle (General.AutoSave)
        s_persist_items[0] = crimson::Toggle(
            "General.AutoSave",
            PickByLang(lang_code, kSelfAutoSaveTitle, std::size(kSelfAutoSaveTitle), "Auto-Save on Change"),
            false,
            PickByLang(lang_code, kSelfAutoSaveDesc, std::size(kSelfAutoSaveDesc), kSelfAutoSaveDesc[0].text));
        s_persist_items[0].current_value = crimson::Value(cfg.auto_save);
        // [GameHTML] settingsview.html:313-329 SettingSlider：独立音量行复用已有滑块结构。
        // [GameHTML] settingsview.html:313-329 SettingSlider: an independent volume row reuses the existing slider structure.
        static const LangText soundTitle[] = {
            {"eng", "Menu Sound Volume"}, {"zho-cn", "菜单音效音量"}, {"zho-tw", "選單音效音量"},
            {"kor", "메뉴 효과음 음량"}, {"jpn", "メニュー効果音の音量"}, {"ger", "Menülautstärke"},
            {"fre", "Volume des sons du menu"}, {"spa-es", "Volumen de sonidos del menú"}, {"spa-mx", "Volumen de sonidos del menú"},
            {"por-br", "Volume dos sons do menu"}, {"rus", "Громкость звуков меню"}, {"ita", "Volume suoni del menu"},
            {"pol", "Głośność dźwięków menu"}, {"tur", "Menü Sesi Düzeyi"}, {"ara", "مستوى صوت القائمة"}};
        static const LangText soundDescription[] = {
            {"eng", "Adjust sounds played by the mod menu and mod sound requests. Set to 0 to mute."},
            {"zho-cn", "调整模组菜单及模组调用的音效音量，设为 0 可静音。"},
            {"zho-tw", "調整模組選單及模組呼叫的音效音量，設為 0 可靜音。"},
            {"kor", "모드 메뉴와 모드에서 재생하는 효과음의 음량을 조절합니다. 0은 음소거입니다."},
            {"jpn", "ModメニューとModが再生する効果音の音量を調整します。0でミュートします。"},
            {"ger", "Lautstärke der Menü- und Mod-Sounds. 0 schaltet sie stumm."},
            {"fre", "Règle les sons du menu et ceux demandés par les mods. 0 coupe le son."},
            {"spa-es", "Ajusta los sonidos del menú y los solicitados por los mods. 0 los silencia."},
            {"spa-mx", "Ajusta los sonidos del menú y los solicitados por los mods. 0 los silencia."},
            {"por-br", "Ajusta os sons do menu e os solicitados pelos mods. 0 silencia os sons."},
            {"rus", "Громкость звуков меню и модов. Значение 0 отключает звук."},
            {"ita", "Regola i suoni del menu e quelli richiesti dai mod. 0 disattiva i suoni."},
            {"pol", "Ustawia głośność dźwięków menu i modów. 0 wycisza dźwięki."},
            {"tur", "Mod menüsü ve modların çaldığı seslerin düzeyini ayarlar. 0 sesi kapatır."},
            {"ara", "اضبط أصوات قائمة التعديلات والأصوات التي تطلبها التعديلات. القيمة 0 تكتم الصوت."}};
        s_persist_items[1] = crimson::IntSlider("Audio.Volume", PickByLang(lang_code, soundTitle, std::size(soundTitle), soundTitle[0].text),
            100, 0, 100, 1, "%d%%", PickByLang(lang_code, soundDescription, std::size(soundDescription), soundDescription[0].text));
        s_persist_items[1].current_value = crimson::Value(static_cast<int>(cfg.ui_sound_volume));

        // 强制手柄 UI 开关（General.ForceGamepadUI）与虚拟手柄测试面板开关（General.VirtualGamepadOverlay）
        // Force gamepad UI toggle (General.ForceGamepadUI) and virtual gamepad test overlay toggle (General.VirtualGamepadOverlay)
        s_test_items[0] = crimson::Toggle(
            "General.ForceGamepadUI",
            PickByLang(lang_code, kSelfForcePadTitle, std::size(kSelfForcePadTitle), "Force Gamepad UI"),
            false,
            PickByLang(lang_code, kSelfForcePadDesc, std::size(kSelfForcePadDesc), kSelfForcePadDesc[0].text));
        s_test_items[0].current_value = crimson::Value(cfg.force_gamepad_ui);

        s_test_items[1] = crimson::Toggle(
            "General.VirtualGamepadOverlay",
            PickByLang(lang_code, kSelfVirtualPadTitle, std::size(kSelfVirtualPadTitle), "Virtual Gamepad Test Panel"),
            false,
            PickByLang(lang_code, kSelfVirtualPadDesc, std::size(kSelfVirtualPadDesc), kSelfVirtualPadDesc[0].text));
        s_test_items[1].current_value = crimson::Value(cfg.virtual_gamepad_overlay);
        s_test_items[2] = crimson::Toggle(
            "General.ForceVirtualKeyboard",
            PickByLang(lang_code, kSelfForceKeyboardTitle, std::size(kSelfForceKeyboardTitle), kSelfForceKeyboardTitle[0].text), false,
            PickByLang(lang_code, kSelfForceKeyboardDesc, std::size(kSelfForceKeyboardDesc), kSelfForceKeyboardDesc[0].text));
        s_test_items[2].current_value = crimson::Value(cfg.force_virtual_keyboard);

        // 组装 General 页的四个区块：本地化 / 快捷键 / 持久化 / 测试与辅助
        // Assemble the four General-page sections: localization / hotkeys / persistence / testing & accessibility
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
            3
        };
        s_sections[2] = {
            "sec_self_radial",
            PickByLang(lang_code, kSelfSecRadial, std::size(kSelfSecRadial), kSelfSecRadial[0].text),
            s_radial_items,
            3
        };
        s_sections[3] = {
            "sec_self_persistence",
            PickByLang(lang_code, kSelfSecPersistence, std::size(kSelfSecPersistence), "Configuration & Saving"),
            s_persist_items,
            2
        };
        s_sections[4] = {
            "sec_self_testing",
            PickByLang(lang_code, kSelfSecTesting, std::size(kSelfSecTesting), "Testing & Accessibility"),
            s_test_items,
            3
        };

        out_content->sections = s_sections;
        out_content->section_count = 5;
        return 1;
    }

    // "Overlays" 页：管理全部 Mod 注册的屏幕叠加层（开关与渲染层级排序）
    // "Overlays" page: manage all mod-registered screen overlay layers (toggle and render-order sorting)
    if (std::strcmp(tab_key, "Overlays") == 0) {
        auto layers = cmm::ModRegistry::Instance().GetOverlayLayersSnapshot();
        if (layers.empty()) {
            static thread_local CrimsonModSettingItem s_empty_item;
            static thread_local CrimsonModSection s_overlay_section;
            const char* emptyMsg = PickByLang(
                lang_code,
                kSelfOverlayEmptyDesc, std::size(kSelfOverlayEmptyDesc),
                "No mod screen overlay layers are currently registered.");
            // 标题留空以避免与上方分组标题重复（且避免硬编码英文）
            // Leave item title empty to avoid duplicating the section header above (and avoid hardcoded English)
            s_empty_item = crimson::LongText("Overlays.Empty", "", emptyMsg);
            s_overlay_section = {
                "sec_self_overlays",
                PickByLang(lang_code, kSelfSecOverlays, std::size(kSelfSecOverlays), "Screen Overlay Management"),
                &s_empty_item,
                1
            };
            out_content->sections = &s_overlay_section;
            out_content->section_count = 1;
            return 1;
        }

        static thread_local std::vector<CrimsonModSettingItem> s_layer_items;
        static thread_local std::vector<std::string> s_layer_keys;
        static thread_local std::vector<std::string> s_layer_titles;
        static thread_local CrimsonModSection s_overlay_section;
        s_layer_items.clear();
        s_layer_keys.clear();
        s_layer_titles.clear();
        s_layer_items.reserve(layers.size());
        s_layer_keys.reserve(layers.size());
        s_layer_titles.reserve(layers.size());

        const char* layerDesc = PickByLang(
            lang_code, kSelfOverlayLayerDesc, std::size(kSelfOverlayLayerDesc), kSelfOverlayLayerDesc[0].text);
        const int32_t totalLayers = static_cast<int32_t>(layers.size());
        for (std::size_t i = 0; i < layers.size(); ++i) {
            const auto& l = layers[i];
            std::string key = "Overlay.Layer:" + l.mod_id + ":" + l.layer_id;
            std::string title = l.display_name + " [" + l.mod_id + "]";
            s_layer_keys.push_back(std::move(key));
            s_layer_titles.push_back(std::move(title));

            auto item = crimson::ReorderItem(
                s_layer_keys.back().c_str(),
                s_layer_titles.back().c_str(),
                l.enabled,
                static_cast<int32_t>(i),
                totalLayers,
                layerDesc);
            s_layer_items.push_back(item);
        }

        s_overlay_section = {
            "sec_self_overlays",
            PickByLang(lang_code, kSelfSecOverlays, std::size(kSelfSecOverlays), "Screen Overlay Management"),
            s_layer_items.data(),
            static_cast<uint32_t>(s_layer_items.size())
        };
        out_content->sections = &s_overlay_section;
        out_content->section_count = 1;
        return 1;
    }

    // "About" 页：展示版本、作者、当前语言、已加载模组数、配置文件与日志路径，以及第三方开源依赖许可
    // "About" page: shows version, author, active language, loaded mod count, config file, log path, and open source licenses
    if (std::strcmp(tab_key, "About") == 0) {
        static thread_local std::string s_about_body;
        static thread_local CrimsonModSettingItem s_about_items[3];
        static thread_local CrimsonModSection s_about_sections[3];

        // 当前语言代码；为空时按英语处理
        // Active language code; defaults to English when empty
        const char* activeCode = (lang_code && lang_code[0]) ? lang_code : "eng";
        const auto& langDesc = cmm::I18nManager::FindLanguageDescriptor(activeCode);
        const auto& labels = PickAboutLabels(activeCode);
        const std::string cfgPath = WideToUtf8(cmm::HostConfigStore::Instance().GetPath());
        const std::string logPath = WideToUtf8(cmm::GetLogFilePath());
        const std::size_t modCount = cmm::ModRegistry::Instance().GetModCount();
        const char* modDesc = PickByLang(lang_code, kSelfModDesc, std::size(kSelfModDesc), kSelfModDesc[0].text);

        // 拼接带多语言标签的关于页正文
        // Compose the About-page body text with localized labels
        s_about_body = std::format(
            "{}\n\n"
            "{}: v{}\n"
            "{}: dofo7777\n"
            "{}\n"
            "{}: {}\n"
            "{}: {}\n"
            "{}: {}\n"
            "{}: {}",
            modDesc,
            labels.version, CRIMSON_MOD_MENU_VERSION_STRING,
            labels.author,
            PickByLang(lang_code, kSelfIconCredit, std::size(kSelfIconCredit), kSelfIconCredit[0].text),
            labels.language, langDesc.native_name,
            labels.mods_loaded, modCount,
            labels.config_file, cfgPath.empty() ? "CrimsonModMenu.ini" : cfgPath,
            labels.session_log, logPath.empty() ? "-" : logPath);

        // [GameHTML] subsettingsview.html:68 #SettingHDRImagePeakLuminance：图标单独成行，随关于页内容滚动。
        // [GameHTML] subsettingsview.html:68 #SettingHDRImagePeakLuminance: keep the icon in a separate row that scrolls with the About content.
        s_about_items[0] = crimson::CustomRow("About.Icon", "", cmm::about_puzzle::kRowHeight, nullptr, true);
        s_about_sections[0] = {
            "sec_self_icon",
            "",
            &s_about_items[0],
            1
        };

        // [GameHTML] settingsview.html:411-416 SubCategoryItem #SubCategoryText：模组名称作为独立分组标题，长文本仅保留正文。
        // [GameHTML] settingsview.html:411-416 SubCategoryItem #SubCategoryText: show the mod name as a separate section header and keep only the body in the long text.
        s_about_items[1] = crimson::LongText(
            "About.Info",
            "",
            s_about_body.c_str());
        s_about_sections[1] = {
            "sec_self_about",
            kSelfModName,
            &s_about_items[1],
            1
        };

        // 分区 3：开源许可（保留分组标题，正文项标题留空避免连续显示两行“开源许可”）
        // Section 3: Open source licenses (keep section header; leave item title empty to avoid duplicate heading)
        s_about_items[2] = crimson::LongText(
            "About.Licenses",
            "",
            reinterpret_cast<const char*>(cmm_generated::kLicenses));
        s_about_sections[2] = {
            "sec_self_license",
            PickByLang(lang_code, kSelfSecLicenses, std::size(kSelfSecLicenses), "Open Source Licenses"),
            &s_about_items[2],
            1
        };

        out_content->sections = s_about_sections;
        out_content->section_count = 3;
        return 1;
    }

    // 未知标签键：返回 0 表示该标签没有内容
    // Unknown tab key: return 0 to indicate there is no content for it
    return 0;
}

// 自绘行复用已有徽记图集；玩法与输入状态在渲染线程内维护。
// The custom row reuses the existing emblem atlas; gameplay and input state stay on the rendering thread.
void SelfRenderCustomRow(const char* tab_key, const char* item_key, const CrimsonCustomRenderContext* ctx, void*) {
    if (ctx && cmm::about_puzzle::Matches(tab_key, item_key)) cmm::about_puzzle::Render(*ctx);
}

int SelfCustomRowInput(const char* tab_key, const char* item_key, const CrimsonCustomInputEvent* event, void*) {
    return event && cmm::about_puzzle::Matches(tab_key, item_key) ? cmm::about_puzzle::Input(*event) : 0;
}

void SelfCustomRowExit(const char* tab_key, const char* item_key, void*) {
    if (cmm::about_puzzle::Matches(tab_key, item_key)) cmm::about_puzzle::StopPlaying();
}

// 宿主回调：设置项变化时同步到配置存储与输入系统
// Host callback: propagate setting changes to the config store and the input system
void SelfOnSettingChanged(const char*, const char* key, const CrimsonSettingValue* val, void*) {
    if (!key || !val) return;
    if (std::strcmp(key, "Audio.Volume") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateUiSoundVolume(static_cast<unsigned>(val->int_val));
        return;
    }
    if (std::strcmp(key, "General.Language") == 0 && val->type == CRIMSON_VALUE_INT) {
        // 切换语言后刷新模组列表与自身标签，让界面立即重新本地化
        // After a language switch, refresh the mod list and the self tab so the UI re-localizes immediately
        ApplySelfLanguageIndex(val->int_val);
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab("CDModMenu", "");
    // 键盘热键变化：写回配置并重新同步输入绑定
    // Keyboard hotkey changed: persist it to the config and re-sync the input bindings
    } else if (std::strcmp(key, "General.ToggleKey") == 0 && val->type == CRIMSON_VALUE_STRING) {
        cmm::HostConfigStore::Instance().UpdateToggleKey(val->str_val ? val->str_val : "");
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    // 手柄组合键变化：写回配置并重新同步输入绑定
    // Gamepad combo changed: persist it to the config and re-sync the input bindings
    } else if (std::strcmp(key, "General.GamepadToggle") == 0 && val->type == CRIMSON_VALUE_STRING) {
        cmm::HostConfigStore::Instance().UpdateGamepadToggle(val->str_val ? val->str_val : "");
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    // 轮盘快捷菜单开关与按键：写回配置并重新同步输入绑定
    // Radial quick menu switch and bindings: persist them to the config and re-sync the input bindings
    } else if (std::strcmp(key, "General.RadialEnabled") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateRadialEnabled(val->bool_val != 0);
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    } else if (std::strcmp(key, "General.RadialKey") == 0 && val->type == CRIMSON_VALUE_STRING) {
        cmm::HostConfigStore::Instance().UpdateRadialKey(val->str_val ? val->str_val : "");
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    } else if (std::strcmp(key, "General.RadialGamepad") == 0 && val->type == CRIMSON_VALUE_STRING) {
        cmm::HostConfigStore::Instance().UpdateRadialGamepad(val->str_val ? val->str_val : "");
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
    // 图标风格立即更新绘制快照，保存仍遵循宿主的手动保存或自动保存设置。
    // Icon style immediately updates the rendering snapshot; persistence follows the host's manual or automatic save setting.
    } else if (std::strcmp(key, "General.GamepadIconStyle") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateGamepadIconStyle(
            val->int_val == 1 ? cmm::GamepadIconStyle::PlayStation : cmm::GamepadIconStyle::Xbox);
    // 自动保存开关变化：写回配置
    // Auto-save toggle changed: persist it to the config
    } else if (std::strcmp(key, "General.AutoSave") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateAutoSave(val->bool_val != 0);
    // 强制手柄界面开关变化：写回配置
    // Force gamepad UI toggle changed: persist it to the config
    } else if (std::strcmp(key, "General.ForceGamepadUI") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateForceGamepadUi(val->bool_val != 0);
    // 虚拟手柄测试面板开关变化：写回配置
    // Virtual gamepad test panel toggle changed: persist it to the config
    } else if (std::strcmp(key, "General.VirtualGamepadOverlay") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateVirtualGamepadOverlay(val->bool_val != 0);
    } else if (std::strcmp(key, "General.ForceVirtualKeyboard") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateForceVirtualKeyboard(val->bool_val != 0);
    // 叠加层开关与排序：原生排序控件组响应
    // Overlay toggle and order: native reorder control group response
    } else if (std::strncmp(key, "Overlay.Layer:", 14) == 0 && val->type == CRIMSON_VALUE_BOOL) {
        const char* sub = key + 14;
        if (const char* colon = std::strchr(sub, ':')) {
            std::string mod_id(sub, colon);
            std::string layer_id(colon + 1);
            cmm::ModRegistry::Instance().SetOverlayLayerEnabled(mod_id, layer_id, val->bool_val != 0);
        }
    // 叠加层开关：启用/禁用 Mod 屏幕叠加层
    // Overlay toggle: enable/disable mod screen overlay layer
    } else if (std::strncmp(key, "Overlay.Enabled.", 16) == 0 && val->type == CRIMSON_VALUE_BOOL) {
        const char* sub = key + 16;
        if (const char* colon = std::strchr(sub, ':')) {
            std::string mod_id(sub, colon);
            std::string layer_id(colon + 1);
            cmm::ModRegistry::Instance().SetOverlayLayerEnabled(mod_id, layer_id, val->bool_val != 0);
        }
    // 叠加层排序层级：调整 Z-Order 并刷新本标签展示顺序
    // Overlay order level: adjust Z-Order and refresh the tab order display
    } else if (std::strncmp(key, "Overlay.Order.", 14) == 0 && (val->type == CRIMSON_VALUE_INT || val->type == CRIMSON_VALUE_FLOAT)) {
        const char* sub = key + 14;
        if (const char* colon = std::strchr(sub, ':')) {
            std::string mod_id(sub, colon);
            std::string layer_id(colon + 1);
            const int zOrder = (val->type == CRIMSON_VALUE_INT) ? val->int_val : static_cast<int>(val->float_val);
            cmm::ModRegistry::Instance().SetOverlayLayerOrder(mod_id, layer_id, zOrder);
            cmm::ModRegistry::Instance().RefreshTab("CDModMenu", "Overlays");
        }
    }
}

// 宿主回调：把 General 页重置为默认配置
// Host callback: reset the General page to the default configuration
void SelfResetDefaults(const char* tab_key, void*) {
    if (!tab_key || std::strcmp(tab_key, "General") == 0) {
        cmm::HostConfigStore::Instance().ResetDefaults();
        ApplySelfLanguageIndex(0);
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab("CDModMenu", "");
    }
}

// 宿主回调：批量接收配置条目并请求异步写盘
// Host callback: bulk-receive config entries and request async disk write
void SelfSaveConfig(const CrimsonModConfigEntry*, std::uint32_t, void*) {
    cmm::HostConfigStore::Instance().RequestAsyncSave();
}

// 注册宿主模组：加载配置、应用语言与热键、注册回调，然后启动叠加层
// Register the host mod: load the config, apply language and hotkeys, register callbacks, then start the overlay
void RegisterMenu() {
    // 把保存唤醒事件交给配置存储，有待保存内容时唤醒工作线程
    // Hand the save-wake event to the config store so it can wake the worker when a save is pending
    cmm::HostConfigStore::Instance().SetSaveWakeEvent(g_save_event);
    cmm::HostConfigStore::Instance().InitDefaultPath(g_self_module);
    const auto cfg = cmm::HostConfigStore::Instance().Load();
    ApplySelfLanguageIndex(cmm::I18nManager::FindLanguageOptionIndex(cfg.language_override));
    SyncInputBindingsFromConfig(cfg);

    // 填写注册结构体；ABI 版本号必须与宿主一致
    // Fill the registration struct; the ABI version must match the host
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = "CDModMenu";
    reg.fallback_name = kSelfModName;
    reg.mod_version = CRIMSON_MOD_MENU_VERSION_STRING;
    reg.mod_author = "dofo7777";
    reg.has_homepage = 0;
    reg.get_mod_info = &SelfGetModInfo;
    reg.get_tabs = &SelfGetTabs;
    reg.get_tab_content = &SelfGetTabContent;
    reg.on_custom_row_render = &SelfRenderCustomRow;
    reg.on_custom_row_input = &SelfCustomRowInput;
    reg.on_custom_row_exit = &SelfCustomRowExit;
    reg.on_setting_changed = &SelfOnSettingChanged;
    reg.reset_defaults = &SelfResetDefaults;
    reg.on_save_config = &SelfSaveConfig;
    cmm::ModRegistry::Instance().RegisterMod(&reg);

    // 启动 DXGI Present 叠加层；失败只记录警告，不致命
    // Start the DXGI Present overlay; failure is only logged as a warning, not fatal
    if (!cmm::Overlay::Instance().Start(g_self_module)) {
        cmm::LogWarn("DXGI Present overlay failed to start");
    }
}

// 后台工作线程：安装崩溃处理与日志系统，注册菜单后进入事件循环
// Background worker thread: install the crash handler and logging, register the menu, then run the event loop
DWORD WINAPI RunMenu(void* pinned_module) {
    cmm::InstallCrashHandler();
    cmm::InitLog(g_self_module);
    if (!cmm::StartCallbackWatchdog()) {
        cmm::LogWarn("Callback watchdog unavailable; elapsed time will only be checked when callbacks return");
    }
    cmm::InitializeSystemFonts();
    // 先等待 150ms 让宿主完成初始化再注册；超时则跳过，避免卡死宿主加载
    // Wait 150 ms for the host to finish initializing before registering; skip on timeout so the host load is never blocked
    if (WaitForSingleObject(g_stop_event, 150) == WAIT_TIMEOUT) {
        RegisterMenu();
        HANDLE wait_handles[2] = { g_stop_event, g_save_event };
        ULONGLONG last_sample = GetTickCount64();
        cmm::SampleLog();
        // 事件循环：响应停止事件与保存唤醒事件，并周期性采样性能日志
        // Event loop: handle the stop and save-wake events and sample performance logs periodically
        for (;;) {
            const DWORD res = WaitForMultipleObjects(2, wait_handles, FALSE, 5000);
            // 收到停止事件：退出循环
            // Stop event received: break out of the loop
            if (res == WAIT_OBJECT_0) break;
            // 收到保存事件：立即冲刷待保存的配置
            // Save event received: flush the pending config save immediately
            if (res == WAIT_OBJECT_0 + 1) {
                cmm::HostConfigStore::Instance().FlushPendingSave();
            }
            const ULONGLONG now = GetTickCount64();
            // 距上次采样已达 60000ms（60 秒）：写一条性能采样日志
            // 60000 ms (60 s) elapsed since the last sample: emit a performance sample log line
            if (now - last_sample >= 60000) {
                cmm::SampleLog();
                last_sample = now;
            }
        }
        // 退出循环前解除保存唤醒事件，并做最后一次落盘、停止叠加层
        // Before leaving the loop: unhook the save-wake event, flush pending saves once more and stop the overlay
        cmm::HostConfigStore::Instance().SetSaveWakeEvent(nullptr);
        cmm::HostConfigStore::Instance().FlushPendingSave();
        cmm::Overlay::Instance().Stop();
    }
    cmm::StopCallbackWatchdog();
    cmm::UninstallCrashHandler();
    cmm::ShutdownLog();
    // 释放固定的模块句柄并退出线程，防止工作线程运行期间 DLL 被卸载
    // Release the pinned module handle and exit the thread so the DLL is not unloaded while the worker runs
    FreeLibraryAndExitThread(static_cast<HMODULE>(pinned_module), 0);
}

} // 匿名命名空间在此结束
// English: end of anonymous namespace

// 导出的关闭接口：通知工作线程停止并等待它退出
// Exported shutdown API: signal the worker thread to stop and wait for it to exit
extern "C" CRIMSON_HOST_API void CrimsonModMenu_Shutdown() {
    if (g_worker && SetEvent(g_stop_event)) {
        WaitForSingleObject(g_worker, INFINITE);
    }
}

// DLL 入口：进程附加时创建事件并启动工作线程；进程分离时清理句柄
// DLL entry point: on process attach create events and start the worker thread; on detach clean up the handles
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    // 进程附加：保存模块句柄、禁用线程库调用，并创建停止/保存事件
    // Process attach: store the module handle, disable thread-library calls, and create the stop/save events
    if (reason == DLL_PROCESS_ATTACH) {
        // 跳过崩溃上报子进程（如 crashpad_handler.exe），仅在游戏主进程初始化
        // Skip crash-reporting helper processes (e.g. crashpad_handler.exe); only initialize in the host game process
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            const wchar_t* slash = wcsrchr(exePath, L'\\');
            const wchar_t* exeName = slash ? (slash + 1) : exePath;
            if (_wcsicmp(exeName, L"crashpad_handler.exe") == 0) {
                return TRUE;
            }
        }
        g_self_module = module;
        DisableThreadLibraryCalls(module);
        g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_save_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        // 事件创建失败：清理已创建的句柄并返回 FALSE，拒绝加载本 DLL
        // Event creation failed: close any handles already created and return FALSE to refuse loading this DLL
        if (!g_stop_event || !g_save_event) {
            if (g_stop_event) CloseHandle(g_stop_event);
            if (g_save_event) CloseHandle(g_save_event);
            return FALSE;
        }
        // 固定模块引用计数，防止工作线程运行期间 DLL 被卸载
        // Pin the module reference count so the DLL is not unloaded while the worker thread runs
        HMODULE pin = nullptr;
        // 通过 RunMenu 函数地址锁定本模块；失败则拒绝加载
        // Pin this module via the address of RunMenu; refuse loading if that fails
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCWSTR>(&RunMenu), &pin)) {
            CloseHandle(g_stop_event);
            CloseHandle(g_save_event);
            return FALSE;
        }
        // 创建后台工作线程，执行 RunMenu
        // Create the background worker thread that runs RunMenu
        g_worker = CreateThread(nullptr, 0, RunMenu, pin, 0, nullptr);
        // 线程创建失败：清理句柄并拒绝加载
        // Thread creation failed: clean up the handles and refuse loading
        if (!g_worker) {
            CloseHandle(g_stop_event);
            CloseHandle(g_save_event);
            return FALSE;
        }
    // 进程分离（且不是进程终止）时：关闭工作线程与事件句柄
    // On process detach (not process termination): close the worker thread and event handles
    } else if (reason == DLL_PROCESS_DETACH && !reserved && g_worker) {
        CloseHandle(g_worker);
        CloseHandle(g_stop_event);
        CloseHandle(g_save_event);
    }
    return TRUE;
}
