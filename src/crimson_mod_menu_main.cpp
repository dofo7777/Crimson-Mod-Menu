#include "core/cmm_diagnostics_text.h"
#include "overlay/cmm_system_fonts.h"
// Crimson Mod Menu 的 DLL 入口源文件：把自身注册为宿主模组，并启动 DXGI 叠加层与后台工作线程
// DLL entry source of Crimson Mod Menu: registers itself as the host mod, and starts the DXGI overlay plus the background worker thread
#include "crimson_mod_menu.hpp"
#include "crimson_mod_menu_version.h"
#include "integrations/bsx_lua/adapter.h"
#include "cmm_licenses.h"
#include "core/cmm_config.h"
#include "core/cmm_log.h"
#include "core/cmm_log_export.h"
#include "core/cmm_background_task.h"
#include "core/cmm_mod_log.h"
#include "core/cmm_memory_scanner.h"
#include "overlay/hook/cmm_managed_hooks.h"
#include "core/cmm_browser_launcher.h"
#include "core/cmm_callback_watchdog.h"
#include "mod_discovery/cmm_registry.h"
#include "mod_discovery/cmm_charts.h"
#include "core/cmm_diagnostics.h"
#include "core/cmm_environment.h"
#include "overlay/hook/cmm_dxgi_present_hook.h"
#include "bridge/cmm_i18n.h"
#include "overlay/cmm_overlay.h"
#include "overlay/cmm_overlay_input.h"
#include "overlay/cmm_overlay_assets.h"
#include "overlay/cmm_about_puzzle.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <format>
#include <iterator>
#include <mutex>
#include <string>

// DllMain 前置声明：工作线程需要用其地址在加载器锁外获取本模块的自保持引用
// Forward declaration of DllMain: the worker thread uses its address to take this module's self-pin outside the loader lock
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved);

namespace {

// 本 DLL 的模块句柄，用于解析自身路径和固定引用计数
// Handle of this DLL module, used to resolve its own path and pin the reference count
HMODULE g_self_module = nullptr;
// 初始化线程持有的自保持模块引用，与 CrimsonRoute 的 g_selfPinModule 对齐；由工作线程在加载器锁外获取
// Self-pin module reference held for the initialization thread, aligned with CrimsonRoute g_selfPinModule; taken by the worker outside the loader lock
HMODULE g_self_pin_module = nullptr;
// 停止事件：通知后台工作线程退出
// Stop event: tells the background worker thread to exit
HANDLE  g_stop_event = nullptr;
// 保存唤醒事件：配置有异步保存挂起时唤醒工作线程
// Save wake event: wakes the worker thread when an async config save is pending
HANDLE  g_save_event = nullptr;
// 后台初始化线程句柄，对应 CrimsonRoute 的 g_initializeThread
// Background initialization thread handle, corresponding to CrimsonRoute g_initializeThread
HANDLE  g_worker = nullptr;
// 初始化线程完成标志与退出码：完成标志门控句柄回收，退出码只记录工作线程的淬火结论
// Initialization-thread completion flag and exit code: the flag gates handle reclamation; the exit code only records the worker's quiesce verdict
std::atomic<bool> g_worker_finished{false};
std::atomic<DWORD> g_worker_exit_code{1};
// 淬火挂起位掩码：overlay / 管理钩子 / 崩溃处理，全部清零才允许卸载并释放自保持引用
// Pending-quiesce bitmask: overlay / managed hooks / crash handler; unload and the self-pin release are allowed only when every bit is clear
constexpr unsigned kQuiesceOverlay = 1u << 0;
constexpr unsigned kQuiesceHooks = 1u << 1;
constexpr unsigned kQuiesceCrashHandler = 1u << 2;
constexpr unsigned kQuiesceAll = kQuiesceOverlay | kQuiesceHooks | kQuiesceCrashHandler;
std::atomic<unsigned> g_quiesce_pending{0};
// 关闭入口互斥体：序列化整个关闭流程；DllMain 内绝不能获取它——持有加载器锁时等待工作线程退出会死锁
// Close-entry mutex: serializes the whole close path; DllMain must never acquire it — waiting for the worker while holding the loader lock deadlocks
std::mutex g_shutdown_mutex;
// 自身界面语言在支持语言列表中的索引；原子类型——设置回调写入与内容查询读取可能跨线程发生
// Index of the self UI language within the supported-language list; atomic because the setting callback writes it while content queries read it across threads
std::atomic<int> g_self_lang_index{0};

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
// 宿主自身注册的模组 ID，注册结构与诊断图表键都使用它
// The mod ID the host registers for itself; both the registration and the diagnostics chart keys use it
constexpr const char* kSelfModId = cmm::kHostModId;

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

// "Diagnostics" 标签名
// Localized names of the "Diagnostics" tab
const LangText kSelfTabDiagnostics[] = {
    { "eng", "Diagnostics" }, { "zho-cn", "诊断" }, { "zho-tw", "診斷" },
    { "kor", "진단" }, { "jpn", "診断" }, { "ger", "Diagnose" },
    { "fre", "Diagnostic" }, { "spa-es", "Diagnóstico" }, { "spa-mx", "Diagnóstico" },
    { "por-br", "Diagnóstico" }, { "rus", "Диагностика" }, { "ita", "Diagnostica" },
    { "pol", "Diagnostyka" }, { "tur", "Tanılama" }, { "ara", "التشخيص" }
};

// "性能诊断" 区块标题
// "Performance diagnostics" section title
const LangText kSelfSecDiagPerformance[] = {
    { "eng", "Performance Diagnostics" }, { "zho-cn", "性能诊断" }, { "zho-tw", "效能診斷" },
    { "kor", "성능 진단" }, { "jpn", "パフォーマンス診断" }, { "ger", "Leistungsdiagnose" },
    { "fre", "Diagnostic de performance" }, { "spa-es", "Diagnóstico de rendimiento" },
    { "spa-mx", "Diagnóstico de rendimiento" }, { "por-br", "Diagnóstico de desempenho" },
    { "rus", "Диагностика производительности" }, { "ita", "Diagnostica prestazioni" },
    { "pol", "Diagnostyka wydajności" }, { "tur", "Performans tanılama" }, { "ara", "تشخيص الأداء" }
};

// "帧节拍" 区块标题
// "Frame timing" section title
const LangText kSelfSecDiagFrame[] = {
    { "eng", "Frame Timing" }, { "zho-cn", "帧节拍" }, { "zho-tw", "影格節奏" },
    { "kor", "프레임 타이밍" }, { "jpn", "フレームタイミング" }, { "ger", "Frame-Takt" },
    { "fre", "Cadence des images" }, { "spa-es", "Cadencia de fotogramas" },
    { "spa-mx", "Cadencia de fotogramas" }, { "por-br", "Cadência de quadros" },
    { "rus", "Ритм кадров" }, { "ita", "Cadenza fotogrammi" },
    { "pol", "Rytm klatek" }, { "tur", "Kare zamanlaması" }, { "ara", "إيقاع الإطارات" }
};

// 占用曲线区块标题与两张曲线行的标题
// Usage curve section title and the two curve row titles
const LangText kSelfSecDiagUsage[] = {
    { "eng", "Live Usage" }, { "zho-cn", "实时占用" }, { "zho-tw", "即時佔用" },
    { "kor", "실시간 사용량" }, { "jpn", "リアルタイム使用量" }, { "ger", "Live-Auslastung" },
    { "fre", "Utilisation en direct" }, { "spa-es", "Uso en directo" }, { "spa-mx", "Uso en directo" },
    { "por-br", "Uso em tempo real" }, { "rus", "Текущая нагрузка" }, { "ita", "Utilizzo in tempo reale" },
    { "pol", "Użycie na żywo" }, { "tur", "Canlı kullanım" }, { "ara", "الاستخدام المباشر" }
};
const LangText kSelfDiagMemoryChart[] = {
    { "eng", "Memory & VRAM" }, { "zho-cn", "内存与显存" }, { "zho-tw", "記憶體與顯存" },
    { "kor", "메모리 및 VRAM" }, { "jpn", "メモリと VRAM" }, { "ger", "Arbeitsspeicher & VRAM" },
    { "fre", "Mémoire & VRAM" }, { "spa-es", "Memoria y VRAM" }, { "spa-mx", "Memoria y VRAM" },
    { "por-br", "Memória e VRAM" }, { "rus", "Память и видеопамять" }, { "ita", "Memoria e VRAM" },
    { "pol", "Pamięć i VRAM" }, { "tur", "Bellek ve VRAM" }, { "ara", "الذاكرة وذاكرة الفيديو" }
};
const LangText kSelfDiagUsageChart[] = {
    { "eng", "CPU & GPU usage" }, { "zho-cn", "处理器与显卡占用" }, { "zho-tw", "處理器與顯示卡佔用" },
    { "kor", "CPU 및 GPU 사용량" }, { "jpn", "CPU と GPU 使用率" }, { "ger", "CPU- & GPU-Auslastung" },
    { "fre", "Utilisation CPU & GPU" }, { "spa-es", "Uso de CPU y GPU" }, { "spa-mx", "Uso de CPU y GPU" },
    { "por-br", "Uso de CPU e GPU" }, { "rus", "Загрузка CPU и GPU" }, { "ita", "Uso di CPU e GPU" },
    { "pol", "Użycie CPU i GPU" }, { "tur", "CPU ve GPU kullanımı" }, { "ara", "استخدام المعالج وكرت الرسوم" }
};

// "叠加层绘制耗时" 区块标题
// "Overlay draw cost" section title
const LangText kSelfSecDiagOverlay[] = {
    { "eng", "Overlay Draw Cost" }, { "zho-cn", "叠加层绘制耗时" }, { "zho-tw", "疊加層繪製耗時" },
    { "kor", "오버레이 그리기 비용" }, { "jpn", "オーバーレイ描画コスト" }, { "ger", "Overlay-Zeichenkosten" },
    { "fre", "Coût de dessin des superpositions" }, { "spa-es", "Coste de dibujo de superposiciones" },
    { "spa-mx", "Coste de dibujo de superposiciones" }, { "por-br", "Custo de desenho das sobreposições" },
    { "rus", "Стоимость отрисовки оверлеев" }, { "ita", "Costo di disegno delle sovrapposizioni" },
    { "pol", "Koszt rysowania nakładek" }, { "tur", "Bindirme çizim maliyeti" }, { "ara", "كلفة رسم الطبقات" }
};

// 性能诊断开关与其说明
// Performance diagnostics toggle and its description
const LangText kSelfDiagEnable[] = {
    { "eng", "Record performance diagnostics" }, { "zho-cn", "记录性能诊断" }, { "zho-tw", "記錄效能診斷" },
    { "kor", "성능 진단 기록" }, { "jpn", "パフォーマンス診断を記録" }, { "ger", "Leistungsdiagnose aufzeichnen" },
    { "fre", "Enregistrer le diagnostic de performance" }, { "spa-es", "Registrar el diagnóstico de rendimiento" },
    { "spa-mx", "Registrar el diagnóstico de rendimiento" }, { "por-br", "Registrar diagnóstico de desempenho" },
    { "rus", "Записывать диагностику производительности" }, { "ita", "Registra la diagnostica prestazioni" },
    { "pol", "Zapisuj diagnostykę wydajności" }, { "tur", "Performans tanılamayı kaydet" }, { "ara", "تسجيل تشخيص الأداء" }
};
const LangText kSelfDiagEnableDesc[] = {
    { "eng", "Samples frame timing and every mod overlay callback; disabled means zero cost." },
    { "zho-cn", "采样帧节拍与每个模组叠加层回调耗时；关闭时没有额外开销。" },
    { "zho-tw", "取樣影格節奏與每個模組疊加層回呼耗時；關閉時沒有額外開銷。" },
    { "kor", "프레임 타이밍과 모든 모드 오버레이 콜백 시간을 샘플링합니다. 끄면 비용이 없습니다." },
    { "jpn", "フレームタイミングと各モッドのオーバーレイコールバック時間を計測します。無効時は負荷がありません。" },
    { "ger", "Erfasst Frame-Takt und jede Overlay-Callback-Zeit; deaktiviert entstehen keine Kosten." },
    { "fre", "Échantillonne la cadence des images et chaque rappel de superposition; désactivé, aucun coût." },
    { "spa-es", "Muestrea la cadencia de fotogramas y cada devolución de superposición; desactivado no cuesta nada." },
    { "spa-mx", "Muestrea la cadencia de fotogramas y cada devolución de superposición; desactivado no cuesta nada." },
    { "por-br", "Amostra a cadência de quadros e cada retorno de sobreposição; desativado não custa nada." },
    { "rus", "Снимает ритм кадров и время каждого колбэка оверлея; при выключении затрат нет." },
    { "ita", "Campiona la cadenza fotogrammi e ogni callback di sovrapposizione; disattivato non costa nulla." },
    { "pol", "Próbkuje rytm klatek i czas każdego wywołania nakładki; wyłączone nic nie kosztuje." },
    { "tur", "Kare zamanlamasını ve her mod bindirme geri çağrısını örnekler; kapalıyken maliyeti yoktur." },
    { "ara", "يأخذ عينات من إيقاع الإطارات وزمن كل نداء طبقة؛ التعطيل بلا كلفة." }
};

struct LogExportText {
    const char* lang;
    const char* title;
    const char* description;
    const char* button;
    const char* saved;
    const char* failed;
    const char* empty;
};

const LogExportText kLogExportText[] = {
    { "eng",
      "Export support package",
      "Saves all .ini, .log, .logs and .dmp files from the Crimson Mod Menu folder and its subfolders to a ZIP on your Desktop.",
      "Export",
      "Support package saved to your Desktop.",
      "Could not save the support package. Check that the files and Desktop are accessible and try again.",
      "No support files found." },
    { "zho-cn",
      "导出支持包",
      "将 Crimson Mod Menu 文件夹及其子文件夹中的所有 .ini、.log、.logs 和 .dmp 文件打包为 ZIP，保存到桌面。",
      "导出",
      "支持包已保存到桌面。",
      "无法保存支持包。请检查文件和桌面是否可以访问，然后重试。",
      "未找到可导出的支持文件。" },
    { "zho-tw",
      "匯出支援套件",
      "將 Crimson Mod Menu 資料夾及其子資料夾中的所有 .ini、.log、.logs 和 .dmp 檔案打包為 ZIP，儲存到桌面。",
      "匯出",
      "支援套件已儲存到桌面。",
      "無法儲存支援套件。請確認檔案和桌面可以存取後再試一次。",
      "找不到可匯出的支援檔案。" },
    { "kor",
      "지원 패키지 내보내기",
      "Crimson Mod Menu 폴더와 하위 폴더의 모든 .ini, .log, .logs, .dmp 파일을 ZIP으로 묶어 바탕 화면에 저장합니다.",
      "내보내기",
      "지원 패키지를 바탕 화면에 저장했습니다.",
      "지원 패키지를 저장할 수 없습니다. 파일과 바탕 화면에 접근할 수 있는지 확인하고 다시 시도하세요.",
      "내보낼 지원 파일이 없습니다." },
    { "jpn",
      "サポートパッケージをエクスポート",
      "Crimson Mod Menu フォルダーとそのサブフォルダーにあるすべての .ini、.log、.logs、.dmp ファイルを ZIP にまとめ、デスクトップに保存します。",
      "エクスポート",
      "サポートパッケージをデスクトップに保存しました。",
      "保存できませんでした。ファイルとデスクトップにアクセスできることを確認し、もう一度お試しください。",
      "エクスポートするファイルがありません。" },
    { "ger",
      "Supportpaket exportieren",
      "Speichert alle Dateien mit den Endungen .ini, .log, .logs und .dmp aus dem Ordner Crimson Mod Menu und seinen Unterordnern als ZIP auf dem Desktop.",
      "Exportieren",
      "Das Supportpaket wurde auf dem Desktop gespeichert.",
      "Das Supportpaket konnte nicht gespeichert werden. Prüfe den Zugriff auf die Dateien und den Desktop.",
      "Keine passenden Dateien gefunden." },
    { "fre",
      "Exporter le dossier d’assistance",
      "Enregistre sur le Bureau une archive ZIP de tous les fichiers .ini, .log, .logs et .dmp du dossier Crimson Mod Menu et de ses sous-dossiers.",
      "Exporter",
      "L’archive d’assistance a été enregistrée sur le Bureau.",
      "Impossible d’enregistrer l’archive. Vérifiez l’accès aux fichiers et au Bureau, puis réessayez.",
      "Aucun fichier à exporter." },
    { "spa-es",
      "Exportar paquete de soporte",
      "Guarda en el escritorio un ZIP con todos los archivos .ini, .log, .logs y .dmp de la carpeta Crimson Mod Menu y sus subcarpetas.",
      "Exportar",
      "El paquete de soporte se ha guardado en el escritorio.",
      "No se pudo guardar el paquete. Comprueba el acceso a los archivos y al escritorio e inténtalo de nuevo.",
      "No se encontraron archivos para exportar." },
    { "spa-mx",
      "Exportar paquete de soporte",
      "Guarda en el escritorio un ZIP con todos los archivos .ini, .log, .logs y .dmp de la carpeta Crimson Mod Menu y sus subcarpetas.",
      "Exportar",
      "El paquete de soporte se ha guardado en el escritorio.",
      "No se pudo guardar el paquete. Comprueba el acceso a los archivos y al escritorio e inténtalo de nuevo.",
      "No se encontraron archivos para exportar." },
    { "por-br",
      "Exportar pacote de suporte",
      "Salva na área de trabalho um ZIP com todos os arquivos .ini, .log, .logs e .dmp da pasta Crimson Mod Menu e de suas subpastas.",
      "Exportar",
      "O pacote de suporte foi salvo na área de trabalho.",
      "Não foi possível salvar o pacote. Confira o acesso aos arquivos e à área de trabalho e tente novamente.",
      "Nenhum arquivo encontrado para exportação." },
    { "rus",
      "Экспорт пакета для поддержки",
      "Сохраняет на рабочем столе ZIP-архив со всеми файлами .ini, .log, .logs и .dmp из папки Crimson Mod Menu и её подпапок.",
      "Экспортировать",
      "Архив для поддержки сохранён на рабочем столе.",
      "Не удалось сохранить архив. Проверьте доступ к файлам и рабочему столу и повторите попытку.",
      "Файлы для экспорта не найдены." },
    { "ita",
      "Esporta pacchetto di supporto",
      "Salva sul desktop un archivio ZIP con tutti i file .ini, .log, .logs e .dmp della cartella Crimson Mod Menu e delle sue sottocartelle.",
      "Esporta",
      "Il pacchetto di supporto è stato salvato sul desktop.",
      "Impossibile salvare il pacchetto. Verifica di poter accedere ai file e al desktop e riprova.",
      "Nessun file da esportare." },
    { "pol",
      "Eksportuj pakiet dla pomocy technicznej",
      "Zapisuje na pulpicie archiwum ZIP ze wszystkimi plikami .ini, .log, .logs i .dmp z folderu Crimson Mod Menu i jego podfolderów.",
      "Eksportuj",
      "Pakiet zapisano na pulpicie.",
      "Nie udało się zapisać pakietu. Sprawdź dostęp do plików i pulpitu, a następnie spróbuj ponownie.",
      "Brak plików do eksportu." },
    { "tur",
      "Destek paketini dışa aktar",
      "Crimson Mod Menu klasörü ve alt klasörlerindeki tüm .ini, .log, .logs ve .dmp dosyalarını masaüstüne bir ZIP dosyası olarak kaydeder.",
      "Dışa aktar",
      "Destek paketi masaüstüne kaydedildi.",
      "Paket kaydedilemedi. Dosyalara ve masaüstüne erişimi kontrol edip yeniden deneyin.",
      "Dışa aktarılacak dosya bulunamadı." },
    { "ara",
      "تصدير حزمة الدعم",
      "يحفظ على سطح المكتب أرشيف ZIP يضم جميع ملفات .ini و.log و.logs و.dmp في مجلد Crimson Mod Menu ومجلداته الفرعية.",
      "تصدير",
      "تم حفظ حزمة الدعم على سطح المكتب.",
      "تعذّر حفظ الحزمة. تحقّق من إمكانية الوصول إلى الملفات وسطح المكتب ثم حاول مجددًا.",
      "لم يتم العثور على ملفات للتصدير." },
};

const LogExportText& GetLogExportText(std::string_view lang) {
    for (const auto& text : kLogExportText) {
        if (lang == text.lang) return text;
    }
    return kLogExportText[0];
}

// 聚合周期与立即写出按钮
// Aggregation period and the write-now button
const LangText kReportLimit[] = {
    { "eng", "Reports kept per type" },
    { "zho-cn", "每类报告保留数量" },
    { "zho-tw", "每類報告保留數量" },
    { "kor", "유형별 보고서 보관 수" },
    { "jpn", "種類ごとのレポート保存数" },
    { "ger", "Berichte pro Typ" },
    { "fre", "Rapports conservés par type" },
    { "spa-es", "Informes por tipo" },
    { "spa-mx", "Informes por tipo" },
    { "por-br", "Relatórios por tipo" },
    { "rus", "Число отчётов каждого типа" },
    { "ita", "Rapporti per tipo" },
    { "pol", "Liczba raportów każdego typu" },
    { "tur", "Tür başına rapor sayısı" },
    { "ara", "عدد التقارير المحفوظة لكل نوع" },
};
const LangText kReportLimitDesc[] = {
    { "eng", "Keep the newest reports of each type. Older reports are deleted automatically." },
    { "zho-cn", "每种类型只保留最近的几份报告。超过此数量时，自动删除最旧的报告。" },
    { "zho-tw", "每種類型只保留最近的幾份報告。超過此數量時，自動刪除最舊的報告。" },
    { "kor", "유형별로 최신 보고서를 보관하고 오래된 보고서는 자동으로 삭제합니다." },
    { "jpn", "種類ごとに最新のレポートを保存します。上限を超えると古いレポートから自動的に削除します。" },
    { "ger", "Die neuesten Berichte jedes Typs bleiben erhalten. Ältere Berichte werden automatisch gelöscht." },
    { "fre", "Conserve les rapports les plus récents de chaque type et supprime automatiquement les plus anciens." },
    { "spa-es", "Conserva los informes más recientes de cada tipo y elimina automáticamente los más antiguos." },
    { "spa-mx", "Conserva los informes más recientes de cada tipo y elimina automáticamente los más antiguos." },
    { "por-br", "Mantém os relatórios mais recentes de cada tipo e exclui os mais antigos automaticamente." },
    { "rus", "Сохраняются последние отчёты каждого типа. Старые отчёты удаляются автоматически." },
    { "ita", "Conserva i rapporti più recenti di ogni tipo ed elimina automaticamente quelli più vecchi." },
    { "pol", "Zachowuje najnowsze raporty każdego typu i automatycznie usuwa starsze." },
    { "tur", "Her türün en yeni raporları saklanır. Eski raporlar otomatik olarak silinir." },
    { "ara", "تُحفظ أحدث التقارير من كل نوع وتُحذف التقارير الأقدم تلقائيًا." },
};
const LangText kSelfDiagPeriod[] = {
    { "eng", "Aggregation period (seconds)" }, { "zho-cn", "聚合周期（秒）" }, { "zho-tw", "彙總週期（秒）" },
    { "kor", "집계 주기(초)" }, { "jpn", "集計周期（秒）" }, { "ger", "Aggregationsintervall (Sekunden)" },
    { "fre", "Période d'agrégation (secondes)" }, { "spa-es", "Periodo de agregación (segundos)" },
    { "spa-mx", "Periodo de agregación (segundos)" }, { "por-br", "Período de agregação (segundos)" },
    { "rus", "Период агрегации (секунды)" }, { "ita", "Periodo di aggregazione (secondi)" },
    { "pol", "Okres agregacji (sekundy)" }, { "tur", "Toplama aralığı (saniye)" }, { "ara", "مدة التجميع (ثوان)" }
};
const LangText kSelfDiagPeriodDesc[] = {
    { "eng", "One aggregated line is written to the log per period." },
    { "zho-cn", "每个周期向日志写入一行聚合结果。" },
    { "zho-tw", "每個週期向日誌寫入一行彙總結果。" },
    { "kor", "주기마다 집계 한 줄을 로그에 기록합니다." },
    { "jpn", "周期ごとに集計結果を一行ログへ書き出します。" },
    { "ger", "Pro Intervall wird eine aggregierte Zeile ins Protokoll geschrieben." },
    { "fre", "Une ligne agrégée est écrite dans le journal par période." },
    { "spa-es", "Cada periodo escribe una línea agregada en el registro." },
    { "spa-mx", "Cada periodo escribe una línea agregada en el registro." },
    { "por-br", "Cada período grava uma linha agregada no log." },
    { "rus", "За период в журнал пишется одна агрегированная строка." },
    { "ita", "Ogni periodo scrive una riga aggregata nel registro." },
    { "pol", "Co okres do dziennika trafia jedna zagregowana linia." },
    { "tur", "Her dönemde günlüğe bir toplu satır yazılır." },
    { "ara", "تُكتب سطر مجمّع واحد في السجل لكل مدة." }
};

// 两张图表的行标题
// Row titles for both charts
const LangText kSelfDiagFpsChart[] = {
    { "eng", "Frame rate" }, { "zho-cn", "帧率" }, { "zho-tw", "影格率" },
    { "kor", "프레임률" }, { "jpn", "フレームレート" }, { "ger", "Bildrate" },
    { "fre", "Fréquence d'images" }, { "spa-es", "Tasa de fotogramas" }, { "spa-mx", "Tasa de fotogramas" },
    { "por-br", "Taxa de quadros" }, { "rus", "Частота кадров" }, { "ita", "Frequenza fotogrammi" },
    { "pol", "Liczba klatek" }, { "tur", "Kare hızı" }, { "ara", "معدل الإطارات" }
};
const LangText kSelfDiagMsChart[] = {
    { "eng", "Frame time" }, { "zho-cn", "帧时间" }, { "zho-tw", "影格時間" },
    { "kor", "프레임 시간" }, { "jpn", "フレーム時間" }, { "ger", "Frame-Zeit" },
    { "fre", "Temps par image" }, { "spa-es", "Tiempo por fotograma" }, { "spa-mx", "Tiempo por fotograma" },
    { "por-br", "Tempo por quadro" }, { "rus", "Время кадра" }, { "ita", "Tempo per fotogramma" },
    { "pol", "Czas klatki" }, { "tur", "Kare süresi" }, { "ara", "زمن الإطار" }
};

// 紧凑性能叠加层的开关与其说明：开关只影响绘制与采样，其它诊断数据照旧记录
// The compact overlay switch and its description: it only gates drawing and sampling while the other diagnostics keep recording
const LangText kSelfHudEnable[] = {
    { "eng", "Compact performance overlay" }, { "zho-cn", "紧凑性能叠加层" }, { "zho-tw", "精簡效能疊加層" },
    { "kor", "간소 성능 오버레이" }, { "jpn", "コンパクト性能オーバーレイ" }, { "ger", "Kompactes Leistungs-Overlay" },
    { "fre", "Superposition de performance compacte" }, { "spa-es", "Superposición de rendimiento compacta" },
    { "spa-mx", "Superposición de rendimiento compacta" }, { "por-br", "Sobreposição de desempenho compacta" },
    { "rus", "Компактный оверлей производительности" }, { "ita", "Sovrapposizione prestazioni compatta" },
    { "pol", "Kompaktowa nakładka wydajności" }, { "tur", "Kompakt performans katmanı" },
    { "ara", "طبقة أداء مدمجة" }
};
const LangText kSelfHudEnableDesc[] = {
    { "eng", "Draws the diagnostics overlay in a screen corner; no cost while diagnostics are off." },
    { "zho-cn", "在屏幕角落绘制诊断叠加层，诊断关闭时没有任何开销。" },
    { "zho-tw", "在螢幕角落繪製診斷疊加層，診斷關閉時沒有任何開銷。" },
    { "kor", "화면 모서리에 진단 오버레이를 그립니다. 진단이 꺼져 있으면 어떤 비용도 없습니다." },
    { "jpn", "画面の隅に診断オーバーレイを描画します。診断が無効なら負荷はありません。" },
    { "ger", "Zeichnet das Diagnose-Overlay in einer Bildschirmecke; bei ausgeschalteter Diagnose ohne Kosten." },
    { "fre", "Affiche la superposition de diagnostic dans un coin de l'écran ; aucun coût quand le diagnostic est désactivé." },
    { "spa-es", "Dibuja la superposición de diagnóstico en una esquina; sin coste con el diagnóstico desactivado." },
    { "spa-mx", "Dibuja la superposición de diagnóstico en una esquina; sin coste con el diagnóstico desactivado." },
    { "por-br", "Desenha a sobreposição de diagnóstico num canto da tela; sem custo com o diagnóstico desativado." },
    { "rus", "Рисует диагностический оверлей в углу экрана; при выключенной диагностике без затрат." },
    { "ita", "Disegna la sovrapposizione diagnostica in un angolo dello schermo; nessun costo con la diagnostica disattivata." },
    { "pol", "Rysuje nakładkę diagnostyczną w rogu ekranu; przy wyłączonej diagnostyce bez kosztu." },
    { "tur", "Tanılama katmanını ekranın bir köşesine çizer; tanılama kapalıyken maliyeti yoktur." },
    { "ara", "يرسم طبقة التشخيص في زاوية الشاشة، دون أي كلفة عند إيقاف التشخيص." }
};
// 叠加层的显示角落与四个选项
// The overlay's display corner and its four choices
const LangText kSelfHudCorner[] = {
    { "eng", "Overlay corner" }, { "zho-cn", "叠加层角落" }, { "zho-tw", "疊加層角落" },
    { "kor", "오버레이 모서리" }, { "jpn", "オーバーレイの位置" }, { "ger", "Ecke der Anzeige" },
    { "fre", "Coin de la superposition" }, { "spa-es", "Esquina de la superposición" },
    { "spa-mx", "Esquina de la superposición" }, { "por-br", "Canto da sobreposição" },
    { "rus", "Угол оверлея" }, { "ita", "Angolo della sovrapposizione" },
    { "pol", "Róg nakładki" }, { "tur", "Katman köşesi" }, { "ara", "زاوية الطبقة" }
};
const LangText kSelfHudCornerTopLeft[] = {
    { "eng", "Top left" }, { "zho-cn", "左上" }, { "zho-tw", "左上" },
    { "kor", "왼쪽 위" }, { "jpn", "左上" }, { "ger", "Oben links" },
    { "fre", "En haut à gauche" }, { "spa-es", "Arriba izquierda" }, { "spa-mx", "Arriba izquierda" },
    { "por-br", "Canto superior esquerdo" }, { "rus", "Слева сверху" }, { "ita", "In alto a sinistra" },
    { "pol", "Lewy górny" }, { "tur", "Sol üst" }, { "ara", "أعلى اليسار" }
};
const LangText kSelfHudCornerTopRight[] = {
    { "eng", "Top right" }, { "zho-cn", "右上" }, { "zho-tw", "右上" },
    { "kor", "오른쪽 위" }, { "jpn", "右上" }, { "ger", "Oben rechts" },
    { "fre", "En haut à droite" }, { "spa-es", "Arriba derecha" }, { "spa-mx", "Arriba derecha" },
    { "por-br", "Canto superior direito" }, { "rus", "Справа сверху" }, { "ita", "In alto a destra" },
    { "pol", "Prawy górny" }, { "tur", "Sağ üst" }, { "ara", "أعلى اليمين" }
};
const LangText kSelfHudCornerBottomLeft[] = {
    { "eng", "Bottom left" }, { "zho-cn", "左下" }, { "zho-tw", "左下" },
    { "kor", "왼쪽 아래" }, { "jpn", "左下" }, { "ger", "Unten links" },
    { "fre", "En bas à gauche" }, { "spa-es", "Abajo izquierda" }, { "spa-mx", "Abajo izquierda" },
    { "por-br", "Canto inferior esquerdo" }, { "rus", "Слева снизу" }, { "ita", "In basso a sinistra" },
    { "pol", "Lewy dolny" }, { "tur", "Sol alt" }, { "ara", "أسفل اليسار" }
};
const LangText kSelfHudCornerBottomRight[] = {
    { "eng", "Bottom right" }, { "zho-cn", "右下" }, { "zho-tw", "右下" },
    { "kor", "오른쪽 아래" }, { "jpn", "右下" }, { "ger", "Unten rechts" },
    { "fre", "En bas à droite" }, { "spa-es", "Abajo derecha" }, { "spa-mx", "Abajo derecha" },
    { "por-br", "Canto inferior direito" }, { "rus", "Справа снизу" }, { "ita", "In basso a destra" },
    { "pol", "Prawy dolny" }, { "tur", "Sağ alt" }, { "ara", "أسفل اليمين" }
};
// 叠加层背景的不透明度与颜色
// The overlay backdrop's opacity and colour
const LangText kSelfHudOpacity[] = {
    { "eng", "Overlay opacity" }, { "zho-cn", "叠加层不透明度" }, { "zho-tw", "疊加層不透明度" },
    { "kor", "오버레이 불투명도" }, { "jpn", "オーバーレイの不透明度" }, { "ger", "Deckkraft der Anzeige" },
    { "fre", "Opacité de la superposition" }, { "spa-es", "Opacidad de la superposición" },
    { "spa-mx", "Opacidad de la superposición" }, { "por-br", "Opacidade da sobreposição" },
    { "rus", "Непрозрачность оверлея" }, { "ita", "Opacità della sovrapposizione" },
    { "pol", "Krycie nakładki" }, { "tur", "Katman opaklığı" }, { "ara", "عتامة الطبقة" }
};
const LangText kSelfHudColor[] = {
    { "eng", "Overlay colour" }, { "zho-cn", "叠加层颜色" }, { "zho-tw", "疊加層顏色" },
    { "kor", "오버레이 색상" }, { "jpn", "オーバーレイの色" }, { "ger", "Farbe der Anzeige" },
    { "fre", "Couleur de la superposition" }, { "spa-es", "Color de la superposición" },
    { "spa-mx", "Color de la superposición" }, { "por-br", "Cor da sobreposição" },
    { "rus", "Цвет оверлея" }, { "ita", "Colore della sovrapposizione" },
    { "pol", "Kolor nakładki" }, { "tur", "Katman rengi" }, { "ara", "لون الطبقة" }
};

// 诊断页宿主自身菜单 UI 的耗时行标题：产品名不翻译，所有语言共用同一个字符串
// Title for the host's own menu UI cost row on the diagnostics page; the product name is never translated, so every
// language shares one string
constexpr const char* kSelfDiagHostTitle = "Crimson Mod Menu (host)";

// 诊断页没有可绘制图层的提示：与叠加层管理页的提示区分，不暗示可以在本页管理图层
// Hint used when the diagnostics page has no layer to plot; unlike the overlay page it never implies management
const LangText kSelfDiagNoLayers[] = {
    { "eng", "No enabled mod overlay layer is currently drawn, so there is no cost to chart." },
    { "zho-cn", "当前没有启用的模组叠加层在绘制，因此没有可绘制的耗时曲线。" },
    { "zho-tw", "目前沒有啟用的模組疊加層在繪製，因此沒有可繪製的耗時曲線。" },
    { "kor", "현재 활성화된 모드 오버레이가 없어 표시할 비용 곡선이 없습니다." },
    { "jpn", "有効なModオーバーレイが描画されていないため、表示できるコスト曲線はありません。" },
    { "ger", "Es wird derzeit keine aktive Mod-Überlagerung gezeichnet, daher gibt es keine Kostenkurve." },
    { "fre", "Aucune superposition active de mod n'est dessinée, il n'y a donc pas de courbe de coût." },
    { "spa-es", "No se está dibujando ninguna superposición activa de mod, así que no hay curva de coste." },
    { "spa-mx", "No se está dibujando ninguna superposición activa de mod, así que no hay curva de coste." },
    { "por-br", "Nenhuma sobreposição ativa de mod está sendo desenhada, então não há curva de custo." },
    { "rus", "Активные оверлеи модов сейчас не рисуются, поэтому кривых стоимости нет." },
    { "ita", "Nessuna sovrapposizione attiva di mod viene disegnata, quindi non ci sono curve di costo." },
    { "pol", "Żadna aktywna nakładka moda nie jest rysowana, więc nie ma krzywych kosztu." },
    { "tur", "Etkin bir mod bindirmesi çizilmediği için maliyet eğrisi yok." },
    { "ara", "لا تُرسم أي طبقة مود نشطة حالياً، لذا لا يوجد منحنى كلفة." }
};

// 环境区块标题
// Environment section title
const LangText kSelfDiagEnvironmentTitle[] = {
    { "eng", "Environment" }, { "zho-cn", "环境" }, { "zho-tw", "環境" },
    { "kor", "환경" }, { "jpn", "環境" }, { "ger", "Umgebung" },
    { "fre", "Environnement" }, { "spa-es", "Entorno" }, { "spa-mx", "Entorno" },
    { "por-br", "Ambiente" }, { "rus", "Окружение" }, { "ita", "Ambiente" },
    { "pol", "Środowisko" }, { "tur", "Ortam" }, { "ara", "البيئة" }
};

// 环境信息行的设置键，顺序与逐行数据一致
// Setting keys of the environment rows, ordered to match the row data
// 内存、显存与聚合周期已经移出本页：前两者改为页首的实时曲线，周期选项移入常规设置。
// Memory, VRAM and the aggregation period left this page: the first two became live curves at the top and the period moved
// into the general settings.
const char* const kSelfDiagEnvKeys[] = {
    "Diagnostics.Env.Version", "Diagnostics.Env.Game", "Diagnostics.Env.Renderer",
    "Diagnostics.Env.Presented", "Diagnostics.Env.Display", "Diagnostics.Env.Gpu",
    "Diagnostics.Env.Cpu", "Diagnostics.Env.Windows", "Diagnostics.Env.Language",
    "Diagnostics.Env.Mods", "Diagnostics.Env.Config", "Diagnostics.Env.Log"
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
    { "tur", "Şu anda kayıtlı mod bindirme katmanı bulunmamaktadır.\nDiğer modlar bindirme kaydettiğinde, burada açma & kapatma ve oluşturma sırası kontrolleriyle listelenecektir." },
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

// "模组通知" 分组与开关的多语言表
// Localized texts of the "Mod Notifications" section and switch
const LangText kSelfSecToasts[] = {
    { "eng", "Mod Notifications" }, { "zho-cn", "模组通知" }, { "zho-tw", "模組通知" },
    { "kor", "모드 알림" }, { "jpn", "Mod通知" }, { "ger", "Mod-Benachrichtigungen" },
    { "fre", "Notifications des mods" }, { "spa-es", "Notificaciones de mods" }, { "spa-mx", "Notificaciones de mods" },
    { "por-br", "Notificações de mods" }, { "rus", "Уведомления модов" }, { "ita", "Notifiche dei mod" },
    { "pol", "Powiadomienia modów" }, { "tur", "Mod Bildirimleri" }, { "ara", "إشعارات التعديلات" }
};

const LangText kSelfToastsTitle[] = {
    { "eng", "Show Mod Notifications" }, { "zho-cn", "显示模组通知" }, { "zho-tw", "顯示模組通知" },
    { "kor", "모드 알림 표시" }, { "jpn", "Mod通知を表示" }, { "ger", "Mod-Benachrichtigungen anzeigen" },
    { "fre", "Afficher les notifications des mods" }, { "spa-es", "Mostrar notificaciones de mods" }, { "spa-mx", "Mostrar notificaciones de mods" },
    { "por-br", "Mostrar notificações de mods" }, { "rus", "Показывать уведомления модов" }, { "ita", "Mostra notifiche dei mod" },
    { "pol", "Pokazuj powiadomienia modów" }, { "tur", "Mod Bildirimlerini Göster" }, { "ara", "إظهار إشعارات التعديلات" }
};

// Toast 文案描述实际通知行为，不限制为屏幕角落。
// Toast help describes notification behavior without restricting it to a screen corner.
const LangText kSelfToastsDesc[] = {
    {"eng","Allow mods to display toast notifications during gameplay without capturing input."},
    {"zho-cn","允许模组在游戏中显示浮动通知，不占用输入。"},
    {"zho-tw","允許模組在遊戲中顯示浮動通知，不佔用輸入。"},
    {"kor","입력을 가로채지 않고 게임 중 모드 알림을 표시합니다."},
    {"jpn","入力を奪わずに、プレイ中の Mod 通知を表示します。"},
    {"ger","Mods dürfen während des Spiels Kurzmitteilungen anzeigen, ohne Eingaben abzufangen."},
    {"fre","Autoriser les notifications éphémères des mods pendant le jeu sans capturer les commandes."},
    {"spa-es","Permitir mensajes emergentes de mods durante el juego sin capturar los controles."},
    {"spa-mx","Permitir mensajes emergentes de mods durante el juego sin capturar los controles."},
    {"por-br","Permitir mensagens instantâneas de mods durante o jogo sem capturar os controles."},
    {"rus","Разрешить всплывающие уведомления модов во время игры без перехвата управления."},
    {"ita","Consenti ai mod di mostrare messaggi temporanei durante il gioco senza acquisire i comandi."},
    {"pol","Zezwalaj na komunikaty modów podczas gry bez przechwytywania sterowania."},
    {"tur","Modların oyun sırasında girişleri engellemeden anlık bildirim göstermesine izin verir."},
    {"ara","السماح للتعديلات بعرض إشعارات منبثقة أثناء اللعب دون اعتراض الإدخال."}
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
    { "fre", "Force l'affichage des icônes manette, des gâchettes d'onglets et du clavier virtuel même au clavier & souris." },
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
    { "kor", "가상 키보드 항상 표시" }, { "jpn", "仮想キーボードを常に表示" },
    { "ger", "Virtuelle Tastatur immer anzeigen" }, { "fre", "Toujours afficher le clavier virtuel" },
    { "spa-es", "Mostrar siempre el teclado virtual" }, { "spa-mx", "Mostrar siempre el teclado virtual" },
    { "por-br", "Sempre mostrar teclado virtual" }, { "rus", "Всегда показывать экранную клавиатуру" },
    { "ita", "Mostra sempre tastiera virtuale" }, { "pol", "Zawsze pokazuj klawiaturę ekranową" },
    { "tur", "Sanal Klavyeyi Her Zaman Göster" }, { "ara", "إظهار لوحة المفاتيح الافتراضية دائماً" }
};
const LangText kSelfForceKeyboardDesc[] = {
    { "eng", "Show the docked virtual keyboard whenever a text field is focused, including mouse mode. The page resizes above it." },
    { "zho-cn", "编辑文本时自动显示底部虚拟键盘，支持鼠标点击和手柄操作；页面自动缩小以避让键盘。" },
    { "zho-tw", "編輯文字時自動顯示底部虛擬鍵盤，支援滑鼠與手把操作；頁面自動縮小以避讓鍵盤。" },
    { "kor", "마우스 모드를 포함해 텍스트 입력란에 초점이 맞춰질 때마다 하단 가상 키보드를 표시합니다. 페이지 높이가 키보드 위로 자동 조정됩니다." },
    { "jpn", "マウス操作時を含め、テキスト欄にフォーカスすると下部に仮想キーボードを表示します。ページはその上に収まるよう自動調整されます。" },
    { "ger", "Zeigt die angedockte virtuelle Tastatur bei jedem fokussierten Textfeld an, auch im Mausmodus. Die Seite passt sich darüber an." },
    { "fre", "Affiche le clavier virtuel ancré dès qu'un champ texte est sélectionné, même à la souris. La page se redimensionne au-dessus." },
    { "spa-es", "Muestra el teclado virtual acoplado al enfocar un campo de texto, incluso con ratón. La página se ajusta encima." },
    { "spa-mx", "Muestra el teclado virtual acoplado al enfocar un campo de texto, incluso con ratón. La página se ajusta arriba." },
    { "por-br", "Exibe o teclado virtual acoplado sempre que um campo de texto estiver em foco, incluindo no modo mouse. A página se ajusta acima dele." },
    { "rus", "Показывает закреплённую экранную клавиатуру при фокусе на текстовом поле, включая режим мыши. Страница подстраивается сверху." },
    { "ita", "Mostra la tastiera virtuale ancorata quando un campo di testo è attivo, anche con il mouse. La pagina si ridimensiona sopra." },
    { "pol", "Pokazuje zadokowaną klawiaturę ekranową po wybraniu pola tekstowego, także w trybie myszy. Strona dopasowuje się powyżej." },
    { "tur", "Fare modu dahil bir metin alanına odaklanıldığında alt sanal klavyeyi gösterir. Sayfa klavyenin üstüne sığacak şekilde daralır." },
    { "ara", "يعرض لوحة المفاتيح الافتراضية المثبتة عند التركيز على أي حقل نصي، بما في ذلك وضع الفأرة، مع تقليص الصفحة فوقها." }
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
    { "eng", "Shows a clickable on-screen gamepad overlay while the menu is open so you can simulate D-pad, A & B & X & Y, LT & RT, and Start inputs with the mouse." },
    { "zho-cn", "在菜单打开时显示一个可点击的虚拟手柄测试叠加层，方便直接用鼠标模拟十字键、A & B & X & Y、LT & RT 与 Start 按键来测试手柄交互。" },
    { "zho-tw", "在選單開啟時顯示一個可點擊的虛擬手把測試疊加層，方便直接用滑鼠模擬十字鍵、A & B & X & Y、LT & RT 與 Start 按鍵來測試手把互動。" },
    { "kor", "메뉴가 열려 있을 때 클릭 가능한 가상 게임패드 오버레이를 표시하여 마우스로 패드 입력을 테스트할 수 있습니다." },
    { "jpn", "メニュー表示中にクリック可能な仮想コントローラーを重ね表示し、マウスでコントローラー操作をテストできます。" },
    { "ger", "Zeigt bei geöffnetem Menü ein anklickbares virtuelles Gamepad-Overlay zum Testen von Steuerkreuz, A & B & X & Y, LT & RT und Start per Maus." },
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

// "许可与声明" 区块标题的多语言表，涵盖 MIT 与第三方许可
// Localized titles for licenses and notices including MIT and third-party terms
const LangText kSelfSecLicenses[] = {
    { "eng", "Licenses & Notices" }, { "zho-cn", "许可与声明" }, { "zho-tw", "許可與聲明" },
    { "kor", "라이선스 및 고지" }, { "jpn", "ライセンスと通知" }, { "ger", "Lizenzen & Hinweise" },
    { "fre", "Licences & mentions" }, { "spa-es", "Licencias y avisos" }, { "spa-mx", "Licencias y avisos" },
    { "por-br", "Licenças e avisos" }, { "rus", "Лицензии и уведомления" }, { "ita", "Licenze e avvisi" },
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
    { "pol", "Klawisz przełączania (Klawiatura)" }, { "tur", "Klavye Açma & Kapama Tuşu" }, { "ara", "مفتاح التبديل (لوحة المفاتيح)" }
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
    {"eng", "Choose Xbox or PlayStation icons, or select Auto to follow the gamepad input. Button bindings stay the same."},
    {"zho-cn", "选择 Xbox 或 PlayStation 按键图标，或选择自动跟随手柄输入。按键绑定不变。"},
    {"zho-tw", "選擇 Xbox 或 PlayStation 按鍵圖示，或選擇自動跟隨控制器輸入。按鍵綁定不變。"},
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

// 按用户要求在设置关于页署名致谢 Ahplla、Daebak 与 Ratrider，保留原始拼写。
// Credit Ahplla, Daebak, and Ratrider in the About page as requested, preserving their original spellings.
const LangText kSelfIconCredit[] = {
    { "eng", "Thanks to Ahplla for creating the Crimson Mod Menu logo and providing many helpful suggestions.\nThanks to Daebak for contributing code.\nThanks to Ratrider for feedback and suggestions." },
    { "zho-cn", "感谢 Ahplla 创建 Crimson Mod Menu 的 Logo 并提供了许多宝贵建议，非常感谢。\n感谢 Daebak 贡献代码。\n感谢 Ratrider 提供的反馈与建议。" },
    { "zho-tw", "感謝 Ahplla 建立 Crimson Mod Menu 的 Logo 並提供了許多寶貴建議，非常感謝。\n感謝 Daebak 貢獻程式碼。\n感謝 Ratrider 提供的意見與建議。" },
    { "kor", "Crimson Mod Menu 로고를 제작하고 많은 조언을 주신 Ahplla님께 깊이 감사드립니다.\n코드 기여를 해 주신 Daebak님께 감사드립니다.\n피드백과 제안을 주신 Ratrider님께 감사드립니다." },
    { "jpn", "Crimson Mod Menu のロゴ制作と多くのご提案をくださった Ahplla さんに心より感謝いたします。\nコードに貢献してくださった Daebak さんに感謝いたします。\nフィードバックとご提案をくださった Ratrider さんに感謝いたします。" },
    { "ger", "Vielen Dank an Ahplla für die Erstellung des Crimson Mod Menu-Logos und viele hilfreiche Vorschläge.\nVielen Dank an Daebak für Codebeiträge.\nVielen Dank an Ratrider für Feedback und Vorschläge." },
    { "fre", "Un grand merci à Ahplla pour la création du logo de Crimson Mod Menu et ses nombreuses suggestions.\nMerci à Daebak pour sa contribution au code.\nMerci à Ratrider pour ses retours et suggestions." },
    { "spa-es", "Muchas gracias a Ahplla por crear el logotipo de Crimson Mod Menu y aportar tantas sugerencias.\nGracias a Daebak por contribuir con código.\nGracias a Ratrider por sus comentarios y sugerencias." },
    { "spa-mx", "Muchas gracias a Ahplla por crear el logotipo de Crimson Mod Menu y aportar tantas sugerencias.\nGracias a Daebak por contribuir con código.\nGracias a Ratrider por sus comentarios y sugerencias." },
    { "por-br", "Muito obrigado a Ahplla por criar o logotipo do Crimson Mod Menu e dar muitas sugestões.\nObrigado a Daebak pela contribuição no código.\nObrigado a Ratrider pelo feedback e sugestões." },
    { "rus", "Большое спасибо Ahplla за создание логотипа Crimson Mod Menu и множество полезных предложений.\nСпасибо Daebak за вклад в код.\nСпасибо Ratrider за отзывы и предложения." },
    { "ita", "Grazie di cuore ad Ahplla per aver creato il logo di Crimson Mod Menu e per i molti suggerimenti.\nGrazie a Daebak per il contributo al codice.\nGrazie a Ratrider per feedback e suggerimenti." },
    { "pol", "Serdeczne podziękowania dla Ahplla za stworzenie logo Crimson Mod Menu i wiele cennych sugestii.\nPodziękowania dla Daebak za wkład w kod.\nPodziękowania dla Ratrider za opinie i sugestie." },
    { "tur", "Crimson Mod Menu logosunu oluşturduğu ve birçok öneri sunduğu için Ahplla'ya çok teşekkürler.\nKod katkısı için Daebak'a teşekkürler.\nGeri bildirim ve önerileri için Ratrider'a teşekkürler." },
    { "ara", "شكرًا جزيلًا لـ Ahplla على تصميم شعار Crimson Mod Menu وتقديم العديد من الاقتراحات.\nشكرًا لـ Daebak على المساهمة في الكود.\nشكرًا لـ Ratrider على الملاحظات والاقتراحات." }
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
    const int clamped = std::clamp(idx, 0, static_cast<int>(langs.size()) - 1);
    g_self_lang_index.store(clamped, std::memory_order_relaxed);
    const char* code = langs[static_cast<std::size_t>(clamped)].code;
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

int SelfGetHomepage(const char* lang_code, CrimsonModHomepage* out_homepage, void*) {
    if (!out_homepage) return 0;
    *out_homepage = {};
    out_homepage->summary = PickByLang(lang_code, kSelfModDesc, std::size(kSelfModDesc), kSelfModDesc[0].text);
    out_homepage->url = "https://www.nexusmods.com/crimsondesert/mods/4701";
    return 1;
}

// 宿主回调：返回固定的 "General"、"Overlays"、"Diagnostics" 与 "About" 四个标签
// Host callback: return the four fixed tabs "General", "Overlays", "Diagnostics" and "About"
int SelfGetTabs(const char* lang_code, CrimsonModTabList* out_tabs, void*) {
    if (!out_tabs) return 0;
    // thread_local 静态缓冲：地址稳定，可以安全地返回给宿主持有
    // thread_local static buffer: stable address, safe to hand to the host for retention
    static thread_local CrimsonModTabDescriptor s_tabs[4];
    s_tabs[0] = { "General",  PickByLang(lang_code, kSelfTabGeneral,  std::size(kSelfTabGeneral),  "General") };
    s_tabs[1] = { "Overlays", PickByLang(lang_code, kSelfTabOverlays, std::size(kSelfTabOverlays), "Overlays") };
    // 诊断页签排在关于之前，且只在性能诊断开启时出现；关闭后页签整体隐藏。
    // The Diagnostics tab sits before About and only exists while performance diagnostics are enabled; switching them off hides the tab entirely.
    int tabCount = 2;
    if (cmm::HostConfigStore::Instance().GetSnapshot().diagnostics_enabled) {
        s_tabs[tabCount++] = { "Diagnostics", PickByLang(lang_code, kSelfTabDiagnostics, std::size(kSelfTabDiagnostics), "Diagnostics") };
    }
    s_tabs[tabCount++] = { "About", PickByLang(lang_code, kSelfTabAbout, std::size(kSelfTabAbout), "About") };
    out_tabs->tabs = s_tabs;
    out_tabs->tab_count = tabCount;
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
        static thread_local CrimsonModSettingItem s_persist_items[4];
        static thread_local CrimsonModSettingItem s_test_items[3];
        static thread_local CrimsonModSettingItem s_toast_items[1];
        static thread_local CrimsonModSettingItem s_diag_items[8];
        static thread_local CrimsonModSection s_sections[8];
        static thread_local CrimsonModSettingItem s_appearance_items[7];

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
        s_loc_items[0].current_value = crimson::Value(g_self_lang_index.load(std::memory_order_relaxed));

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
        static constexpr LangText kPadAuto[] = {
            {"eng", "Auto"}, {"zho-cn", "自动"}, {"zho-tw", "自動"}, {"jpn", "自動"}, {"kor", "자동"},
            {"fre", "Automatique"}, {"ger", "Automatisch"}, {"spa-es", "Automático"}, {"spa-mx", "Automático"},
            {"ita", "Automatico"}, {"por-br", "Automático"}, {"rus", "Авто"}, {"pol", "Automatycznie"}, {"tur", "Otomatik"},
            {"ara", "تلقائي"}
        };
        // 选项顺序：Auto 置首（与语言下拉框一致）；持久化按字符串存取，索引仅为内存态，调整顺序不影响已保存配置。
        // Option order: Auto first (consistent with the language dropdown); persistence is string-based, indices are in-memory only, so reordering does not affect saved configs.
        static thread_local const char* kPadStyles[] = {"Auto", "Xbox", "PlayStation"};
        kPadStyles[0] = PickByLang(lang_code, kPadAuto, std::size(kPadAuto), "Auto");
        s_input_items[2] = crimson::Dropdown("General.GamepadIconStyle",
            PickByLang(lang_code, kSelfPadStyleTitle, std::size(kSelfPadStyleTitle), kSelfPadStyleTitle[0].text),
            1, kPadStyles,
            PickByLang(lang_code, kSelfPadStyleDesc, std::size(kSelfPadStyleDesc), kSelfPadStyleDesc[0].text));
        s_input_items[2].current_value = crimson::Value(cfg.gamepad_icon_style == cmm::GamepadIconStyle::Auto ? 0 :
            cfg.gamepad_icon_style == cmm::GamepadIconStyle::PlayStation ? 2 : 1);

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
            "Back,RightShoulder",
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
        static const LangText loggingTitle[] = {
            {"eng", "Diagnostic Logging"}, {"zho-cn", "启用诊断日志"}, {"zho-tw", "啟用診斷日誌"},
            {"kor", "진단 로그 사용"}, {"jpn", "診断ログを有効化"}, {"ger", "Diagnoseprotokoll"},
            {"fre", "Journalisation"}, {"spa-es", "Registro de diagnóstico"}, {"spa-mx", "Registro de diagnóstico"},
            {"por-br", "Registro de diagnóstico"}, {"rus", "Журнал диагностики"}, {"ita", "Log di diagnostica"},
            {"pol", "Dziennik diagnostyczny"}, {"tur", "Tanılama Günlüğü"}, {"ara", "سجل التشخيص"}};
        static const LangText loggingDescription[] = {
            {"eng", "Write host diagnostic logs to disk. Disable to stop writing log files."},
            {"zho-cn", "将宿主运行诊断日志写入磁盘文件；关闭后不再生成或写入日志文件。"},
            {"zho-tw", "將宿主執行診斷日誌寫入磁碟檔案；關閉後不再產生或寫入日誌檔案。"},
            {"kor", "진단 로그를 디스크에 기록합니다. 끄면 로그 파일을 작성하지 않습니다."},
            {"jpn", "診断ログをディスクに書き込みます。オフにするとログ出力を停止します。"},
            {"ger", "Schreibt Diagnoseprotokolle auf die Festplatte. Deaktivieren stoppt die Protokollausgabe."},
            {"fre", "Enregistre les journaux de diagnostic sur le disque. Désactivez pour arrêter l'écriture."},
            {"spa-es", "Guarda registros de diagnóstico en disco. Desactívalo para dejar de escribir registros."},
            {"spa-mx", "Guarda registros de diagnóstico en disco. Desactívalo para dejar de escribir registros."},
            {"por-br", "Grava logs de diagnóstico no disco. Desative para parar de gravar arquivos de log."},
            {"rus", "Записывает диагностический журнал на диск. Отключите, чтобы остановить запись."},
            {"ita", "Scrive i log di diagnostica su disco. Disattiva per interrompere la scrittura."},
            {"pol", "Zapisuje dziennik diagnostyczny na dysku. Wyłącz, aby zatrzymać zapis."},
            {"tur", "Tanılama günlüklerini diske yazar. Günlük dosyası yazmayı durdurmak için kapatın."},
            {"ara", "يكتب سجلات التشخيص على القرص. عطّله لإيقاف كتابة ملفات السجل."}};
        s_persist_items[2] = crimson::Toggle(
            "General.LoggingEnabled",
            PickByLang(lang_code, loggingTitle, std::size(loggingTitle), loggingTitle[0].text),
            true,
            PickByLang(lang_code, loggingDescription, std::size(loggingDescription), loggingDescription[0].text));
        s_persist_items[2].current_value = crimson::Value(cfg.logging_enabled);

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

        // 组装 General 页的六个区块：本地化 & 快捷键 & 轮盘 & 持久化 & 测试与辅助 & 通知
        // Assemble the General-page sections: localization & hotkeys & radial & persistence & testing & toasts
        // 每个区块使用独立下标，新增区块前先扩大数组并同步 section_count，避免互相覆盖导致开关消失
        // Give every section its own index, and grow the array together with section_count before adding one, so sections cannot overwrite each other and hide their toggles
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
        // [GameHTML] settingsview.html:338 SettingEnumSlider 将后端显示为独立的枚举行。
        // [GameHTML] settingsview.html:338 SettingEnumSlider presents the backend in its own enum row.
        const auto& rendererI18n = cmm::I18nManager::Instance();
        const char* rendererLanguage = lang_code ? lang_code : "";
        static thread_local std::string rendererTitle, rendererDescription, presentLabel, dcompLabel;
        static thread_local const char* rendererOptions[2];
        rendererTitle = rendererI18n.GetTextForLanguage(rendererLanguage, "cmm_renderer_title");
        rendererDescription = rendererI18n.GetTextForLanguage(rendererLanguage, "cmm_renderer_description");
        presentLabel = rendererI18n.GetTextForLanguage(rendererLanguage, "cmm_renderer_present");
        dcompLabel = rendererI18n.GetTextForLanguage(rendererLanguage, "cmm_renderer_dcomp");
        rendererOptions[0] = presentLabel.c_str();
        rendererOptions[1] = dcompLabel.c_str();
        s_persist_items[3] = crimson::RequiresRestart(crimson::Dropdown(cmm::kHostRendererKey,
            rendererTitle.c_str(),
            0, rendererOptions));
        s_persist_items[3].description = rendererDescription.c_str();
        s_persist_items[3].current_value = crimson::Value(static_cast<int>(cfg.renderer));
        s_sections[3] = {
            "sec_self_persistence",
            PickByLang(lang_code, kSelfSecPersistence, std::size(kSelfSecPersistence), "Configuration & Saving"),
            s_persist_items,
            static_cast<uint32_t>(std::size(s_persist_items))
        };
        s_sections[4] = {
            "sec_self_testing",
            PickByLang(lang_code, kSelfSecTesting, std::size(kSelfSecTesting), "Testing & Accessibility"),
            s_test_items,
            3
        };

        // [GameHTML] settingsview.html:66-76；[GameCSS] selection.css:5-11：通知开关作为独立设置行。
        // [GameHTML] settingsview.html:66-76; [GameCSS] selection.css:5-11: the notification toggle is a standalone settings row.
        s_toast_items[0]=crimson::Toggle("Notifications.Enabled",
            PickByLang(lang_code,kSelfToastsTitle,std::size(kSelfToastsTitle),kSelfToastsTitle[0].text),true,
            PickByLang(lang_code,kSelfToastsDesc,std::size(kSelfToastsDesc),kSelfToastsDesc[0].text));
        s_toast_items[0].current_value=crimson::Value(cfg.toasts_enabled);
        s_sections[5]={"sec_self_toasts",PickByLang(lang_code,kSelfSecToasts,std::size(kSelfSecToasts),kSelfSecToasts[0].text),s_toast_items,1};
        // [GameHTML] settingsview.html:313-360：背景设置使用独立枚举行与滑块行，沿用原生控件结构。
        // [GameHTML] settingsview.html:313-360: background settings use separate enum and slider rows with native control structure.
        static const LangText appearanceTitle[] = {
            {"eng", "Background"}, {"zho-cn", "背景"}, {"zho-tw", "背景"},
            {"kor", "배경"}, {"jpn", "背景"}, {"ger", "Hintergrund"},
            {"fre", "Arrière-plan"}, {"spa-es", "Fondo"}, {"spa-mx", "Fondo"},
            {"por-br", "Plano de fundo"}, {"rus", "Фон"}, {"ita", "Sfondo"},
            {"pol", "Tło"}, {"tur", "Arka Plan"}, {"ara", "الخلفية"}};
        static const LangText modeTitle[] = {
            {"eng", "Menu Background"}, {"zho-cn", "菜单背景"}, {"zho-tw", "選單背景"},
            {"kor", "메뉴 배경"}, {"jpn", "メニュー背景"}, {"ger", "Menühintergrund"},
            {"fre", "Fond du menu"}, {"spa-es", "Fondo del menú"}, {"spa-mx", "Fondo del menú"},
            {"por-br", "Fundo do menu"}, {"rus", "Фон меню"}, {"ita", "Sfondo menu"},
            {"pol", "Tło menu"}, {"tur", "Menü Arka Planı"}, {"ara", "خلفية القائمة"}};
        static const LangText menuOpacityTitle[] = {
            {"eng", "Menu Background Opacity"}, {"zho-cn", "菜单背景不透明度"}, {"zho-tw", "選單背景不透明度"},
            {"kor", "메뉴 배경 불투명도"}, {"jpn", "メニュー背景の不透明度"}, {"ger", "Menühintergrund-Deckkraft"},
            {"fre", "Opacité du fond du menu"}, {"spa-es", "Opacidad del fondo del menú"}, {"spa-mx", "Opacidad del fondo del menú"},
            {"por-br", "Opacidade do fundo do menu"}, {"rus", "Непрозрачность фона меню"}, {"ita", "Opacità sfondo menu"},
            {"pol", "Krycie tła menu"}, {"tur", "Menü Arka Plan Opaklığı"}, {"ara", "عتامة خلفية القائمة"}};
        static const LangText radialOpacityTitle[] = {
            {"eng", "Radial Background Opacity"}, {"zho-cn", "轮盘背景不透明度"}, {"zho-tw", "輪盤背景不透明度"},
            {"kor", "방사형 메뉴 배경 불투명도"}, {"jpn", "リングメニュー背景の不透明度"}, {"ger", "Radiale Hintergrund-Deckkraft"},
            {"fre", "Opacité du fond radial"}, {"spa-es", "Opacidad del fondo radial"}, {"spa-mx", "Opacidad del fondo radial"},
            {"por-br", "Opacidade do fundo radial"}, {"rus", "Непрозрачность фона колеса"}, {"ita", "Opacità sfondo radiale"},
            {"pol", "Krycie tła kołowego"}, {"tur", "Dairesel Menü Arka Plan Opaklığı"}, {"ara", "عتامة الخلفية الدائرية"}};
        static const LangText modeDescription[] = {
            {"eng", "Automatic follows the local player state. Gameplay uses the game's translucent settings background. Choose a background manually if automatic detection is unavailable."},
            {"zho-cn", "自动模式跟随本地角色状态，进入游戏后使用游戏设置页的半透明背景。自动检测不可用时可手动选择背景。"},
            {"zho-tw", "自動模式跟隨本地角色狀態，進入遊戲後使用遊戲設定頁的半透明背景。自動偵測不可用時可手動選擇背景。"},
            {"kor", "자동 모드는 로컬 플레이어 상태를 따라 게임 진입 시 반투명 설정 배경을 사용합니다. 자동 감지가 되지 않으면 수동으로 선택할 수 있습니다."},
            {"jpn", "自動はローカルプレイヤーの状態に追従し、ゲーム中は半透明の設定背景を使用します。自動判定できない場合は手動で選択できます。"},
            {"ger", "Automatisch folgt dem lokalen Spielerzustand und nutzt im Spiel den halbtransparenten Einstellungshintergrund. Bei Bedarf manuell wählen."},
            {"fre", "Automatique suit l'état du joueur local et utilise le fond translucide en jeu. Choisissez manuellement si la détection automatique échoue."},
            {"spa-es", "Automático sigue el estado del jugador local y usa el fondo translúcido en partida. Elige uno manual si la detección falla."},
            {"spa-mx", "Automático sigue el estado del jugador local y usa el fondo translúcido en partida. Elige uno manual si la detección falla."},
            {"por-br", "Automático acompanha o estado do jogador local e usa o fundo translúcido em jogo. Escolha manualmente se a detecção falhar."},
            {"rus", "Автоматически отслеживает состояние игрока и использует полупрозрачный фон в игре. При сбое можно выбрать вручную."},
            {"ita", "Automatico segue lo stato del giocatore locale e usa lo sfondo traslucido in gioco. Scegli manualmente se il rilevamento fallisce."},
            {"pol", "Automatycznie śledzi stan gracza i używa półprzezroczystego tła w grze. Wybierz ręcznie, jeśli wykrywanie zawiedzie."},
            {"tur", "Otomatik mod yerel oyuncu durumunu izler ve oyunda yarı saydam arka plan kullanır. Algılama çalışmazsa elle seçilebilir."},
            {"ara", "يتبع الوضع التلقائي حالة اللاعب المحلي ويستخدم الخلفية شبه الشفافة أثناء اللعب. يمكن الاختيار يدوياً عند تعذر الكشف."}};
        static const LangText opacityDescription[] = {
            {"eng", "0 makes the background transparent. 100 uses the original background strength. Text and controls keep their opacity."},
            {"zho-cn", "0 为全透明，100 为原生背景强度。文字与控件的不透明度保持不变。"},
            {"zho-tw", "0 為全透明，100 為原生背景強度。文字與控制項的不透明度保持不變。"},
            {"kor", "0은 완전 투명, 100은 기본 배경 강도입니다. 텍스트와 컨트롤의 불투명도는 유지됩니다."},
            {"jpn", "0 で完全透明、100 で元の背景の濃さになります。文字やコントロールの不透明度は変わりません。"},
            {"ger", "0 macht den Hintergrund transparent, 100 nutzt die Originalstärke. Text und Steuerelemente behalten ihre Deckkraft."},
            {"fre", "0 rend le fond transparent, 100 utilise l'intensité d'origine. Le texte et les contrôles gardent leur opacité."},
            {"spa-es", "0 hace el fondo transparente y 100 usa la intensidad original. El texto y los controles conservan su opacidad."},
            {"spa-mx", "0 hace el fondo transparente y 100 usa la intensidad original. El texto y los controles conservan su opacidad."},
            {"por-br", "0 torna o fundo transparente e 100 usa a força original. Texto e controles mantêm sua opacidade."},
            {"rus", "0 делает фон прозрачным, 100 использует исходную плотность. Текст и элементы управления сохраняют непрозрачность."},
            {"ita", "0 rende lo sfondo trasparente e 100 usa l'intensità originale. Testo e controlli mantengono la loro opacità."},
            {"pol", "0 oznacza pełną przezroczystość, a 100 oryginalną moc tła. Tekst i kontrolki zachowują swoje krycie."},
            {"tur", "0 arka planı saydam yapar, 100 özgün yoğunluğu kullanır. Metin ve denetimlerin opaklığı korunur."},
            {"ara", "القيمة 0 تجعل الخلفية شفافة، و100 تستخدم الشدة الأصلية، مع بقاء عتامة النص وعناصر التحكم ثابتة."}};
        static const LangText modeAutoLabel[] = {
            {"eng", "Automatic"}, {"zho-cn", "自动"}, {"zho-tw", "自動"},
            {"kor", "자동"}, {"jpn", "自動"}, {"ger", "Automatisch"},
            {"fre", "Automatique"}, {"spa-es", "Automático"}, {"spa-mx", "Automático"},
            {"por-br", "Automático"}, {"rus", "Авто"}, {"ita", "Automatico"},
            {"pol", "Automatycznie"}, {"tur", "Otomatik"}, {"ara", "تلقائي"}};
        static const LangText modeMainMenuLabel[] = {
            {"eng", "Main Menu"}, {"zho-cn", "主菜单"}, {"zho-tw", "主選單"},
            {"kor", "메인 메뉴"}, {"jpn", "メインメニュー"}, {"ger", "Hauptmenü"},
            {"fre", "Menu principal"}, {"spa-es", "Menú principal"}, {"spa-mx", "Menú principal"},
            {"por-br", "Menu principal"}, {"rus", "Главное меню"}, {"ita", "Menu principale"},
            {"pol", "Menu główne"}, {"tur", "Ana Menü"}, {"ara", "القائمة الرئيسية"}};
        static const LangText modeGameplayLabel[] = {
            {"eng", "Gameplay"}, {"zho-cn", "游玩中"}, {"zho-tw", "遊玩中"},
            {"kor", "게임 플레이"}, {"jpn", "ゲームプレイ"}, {"ger", "Spiel"},
            {"fre", "En jeu"}, {"spa-es", "En partida"}, {"spa-mx", "En partida"},
            {"por-br", "Em jogo"}, {"rus", "В игре"}, {"ita", "In gioco"},
            {"pol", "W grze"}, {"tur", "Oyun İçi"}, {"ara", "أثناء اللعب"}};
        // thread_local 选项数组：内容回调可能被注册表从多个线程并发调用，共享静态数组会数据竞争
        // thread_local option array: the registry can invoke the content callback from several threads concurrently, so a shared static array would race
        static thread_local const char* modes[3]{};
        modes[0] = PickByLang(lang_code, modeAutoLabel, std::size(modeAutoLabel), modeAutoLabel[0].text);
        modes[1] = PickByLang(lang_code, modeMainMenuLabel, std::size(modeMainMenuLabel), modeMainMenuLabel[0].text);
        modes[2] = PickByLang(lang_code, modeGameplayLabel, std::size(modeGameplayLabel), modeGameplayLabel[0].text);
        s_appearance_items[0] = crimson::Item(CRIMSON_CONTROL_DROPDOWN, "Appearance.MenuBackground",
            PickByLang(lang_code,modeTitle,std::size(modeTitle),modeTitle[0].text),crimson::Value(0));
        s_appearance_items[0].constraints.options = modes;
        s_appearance_items[0].constraints.option_count = 3;
        s_appearance_items[0].description = PickByLang(lang_code,modeDescription,std::size(modeDescription),modeDescription[0].text);
        s_appearance_items[0].current_value = crimson::Value(static_cast<int>(cfg.menu_background));
        s_appearance_items[1] = crimson::IntSlider("Appearance.MenuBackgroundOpacity",
            PickByLang(lang_code,menuOpacityTitle,std::size(menuOpacityTitle),menuOpacityTitle[0].text),100,0,100,1,"%d%%",
            PickByLang(lang_code,opacityDescription,std::size(opacityDescription),opacityDescription[0].text));
        s_appearance_items[1].current_value = crimson::Value(static_cast<int>(cfg.menu_background_opacity));
        s_appearance_items[2] = crimson::IntSlider("Appearance.RadialBackgroundOpacity",
            PickByLang(lang_code,radialOpacityTitle,std::size(radialOpacityTitle),radialOpacityTitle[0].text),100,0,100,1,"%d%%",
            PickByLang(lang_code,opacityDescription,std::size(opacityDescription),opacityDescription[0].text));
        s_appearance_items[2].current_value = crimson::Value(static_cast<int>(cfg.radial_background_opacity));
        // 自动透明度：根据游戏画面亮度自动调整菜单背景不透明度（仅非 DirectComposition 后端生效）。
        // Auto-opacity: automatically adjusts menu backdrop opacity based on game-frame brightness
        // (only effective on the non-DirectComposition backend).
        static const LangText autoOpacityTitle[] = {
            {"eng", "Auto Opacity (Brightness)"}, {"zho-cn", "自动透明度（亮度感应）"}, {"zho-tw", "自動透明度（亮度感應）"},
            {"kor", "자동 투명도 (밝기 감지)"}, {"jpn", "自動不透明度（明るさ連動）"}, {"ger", "Autom. Transparenz (Helligkeit)"},
            {"fre", "Opacité auto (luminosité)"}, {"spa-es", "Opacidad auto (brillo)"}, {"spa-mx", "Opacidad auto (brillo)"},
            {"por-br", "Opacidade auto (brilho)"}, {"rus", "Автопрозрачность (яркость)"}, {"ita", "Opacità auto (luminosità)"},
            {"pol", "Auto-przezroczystość (jasność)"}, {"tur", "Otomatik opaklık (parlaklık)"}, {"ara", "تعتيم تلقائي (السطوع)"}};
        static const LangText autoOpacityDesc[] = {
            {"eng", "When the menu opens, samples the game frame brightness and adjusts backdrop opacity. Only works on the Present backend (non-DirectComposition). Off by default."},
            {"zho-cn", "打开菜单时采样游戏画面亮度并自动调整背景不透明度。仅 Present 后端（非 DirectComposition）生效。默认关闭。"},
            {"zho-tw", "開啟選單時采樣遊戲畫面亮度並自動調整背景不透明度。僅 Present 後端（非 DirectComposition）生效。預設關閉。"}};
        s_appearance_items[3] = crimson::Toggle("Appearance.AutoOpacityEnabled",
            PickByLang(lang_code, autoOpacityTitle, std::size(autoOpacityTitle), autoOpacityTitle[0].text),
            false,
            PickByLang(lang_code, autoOpacityDesc, std::size(autoOpacityDesc), autoOpacityDesc[0].text));
        s_appearance_items[3].current_value = crimson::Value(cfg.auto_opacity_enabled);
        static const LangText autoOpacityDarkTitle[] = {
            {"eng", "Dark Scene Opacity"}, {"zho-cn", "较暗画面不透明度"}, {"zho-tw", "較暗畫面不透明度"},
            {"kor", "어두운 화면 불투명도"}, {"jpn", "暗い画面の不透明度"}, {"ger", "Transparenz bei dunkler Szene"},
            {"fre", "Opacité scène sombre"}, {"spa-es", "Opacidad escena oscura"}, {"spa-mx", "Opacidad escena oscura"},
            {"por-br", "Opacidade cena escura"}, {"rus", "Непрозрачность тёмной сцены"}, {"ita", "Opacità scena scura"},
            {"pol", "Krycie ciemnej sceny"}, {"tur", "Koyu sahne opaklığı"}, {"ara", "تعتيم المشهد الداكن"}};
        s_appearance_items[4] = crimson::IntSlider("Appearance.AutoOpacityDark",
            PickByLang(lang_code, autoOpacityDarkTitle, std::size(autoOpacityDarkTitle), autoOpacityDarkTitle[0].text),
            85, 0, 100, 5, "%d%%",
            PickByLang(lang_code, autoOpacityDesc, std::size(autoOpacityDesc), autoOpacityDesc[0].text));
        s_appearance_items[4].current_value = crimson::Value(static_cast<int>(cfg.auto_opacity_dark));
        static const LangText autoOpacityBrightTitle[] = {
            {"eng", "Bright Scene Opacity"}, {"zho-cn", "较亮画面不透明度"}, {"zho-tw", "較亮畫面不透明度"},
            {"kor", "밝은 화면 불투명도"}, {"jpn", "明るい画面の不透明度"}, {"ger", "Transparenz bei heller Szene"},
            {"fre", "Opacité scène claire"}, {"spa-es", "Opacidad escena clara"}, {"spa-mx", "Opacidad escena clara"},
            {"por-br", "Opacidade cena clara"}, {"rus", "Непрозрачность светлой сцены"}, {"ita", "Opacità scena chiara"},
            {"pol", "Krycie jasnej sceny"}, {"tur", "Parlak sahne opaklığı"}, {"ara", "تعتيم المشهد الساطع"}};
        s_appearance_items[5] = crimson::IntSlider("Appearance.AutoOpacityBright",
            PickByLang(lang_code, autoOpacityBrightTitle, std::size(autoOpacityBrightTitle), autoOpacityBrightTitle[0].text),
            45, 0, 100, 5, "%d%%",
            PickByLang(lang_code, autoOpacityDesc, std::size(autoOpacityDesc), autoOpacityDesc[0].text));
        s_appearance_items[5].current_value = crimson::Value(static_cast<int>(cfg.auto_opacity_bright));
        static const LangText autoOpacityThresholdTitle[] = {
            {"eng", "Brightness Threshold"}, {"zho-cn", "亮度阈值"}, {"zho-tw", "亮度閾值"},
            {"kor", "밝기 임계값"}, {"jpn", "明るさの閾値"}, {"ger", "Helligkeitsschwelle"},
            {"fre", "Seuil de luminosité"}, {"spa-es", "Umbral de brillo"}, {"spa-mx", "Umbral de brillo"},
            {"por-br", "Limite de brilho"}, {"rus", "Порог яркости"}, {"ita", "Soglia di luminosità"},
            {"pol", "Próg jasności"}, {"tur", "Parlaklık eşiği"}, {"ara", "عتبة السطوع"}};
        s_appearance_items[6] = crimson::IntSlider("Appearance.AutoOpacityThreshold",
            PickByLang(lang_code, autoOpacityThresholdTitle, std::size(autoOpacityThresholdTitle), autoOpacityThresholdTitle[0].text),
            128, 0, 255, 1, "%d",
            PickByLang(lang_code, autoOpacityDesc, std::size(autoOpacityDesc), autoOpacityDesc[0].text));
        s_appearance_items[6].current_value = crimson::Value(static_cast<int>(cfg.auto_opacity_threshold));
        s_sections[6] = {"sec_self_appearance",PickByLang(lang_code,appearanceTitle,std::size(appearanceTitle),appearanceTitle[0].text),s_appearance_items,7};
        // 性能诊断开关放在这里：诊断页签只在这个开关打开时出现，关掉后页签整体消失。
        // The performance diagnostics switch lives here: the Diagnostics tab only exists while this switch is on, so turning it off removes the whole tab.
        s_diag_items[0] = crimson::Toggle(
            "Diagnostics.Enabled",
            PickByLang(lang_code, kSelfDiagEnable, std::size(kSelfDiagEnable), kSelfDiagEnable[0].text),
            false,
            PickByLang(lang_code, kSelfDiagEnableDesc, std::size(kSelfDiagEnableDesc), kSelfDiagEnableDesc[0].text));
        s_diag_items[0].current_value = crimson::Value(cfg.diagnostics_enabled);
        // 聚合周期与开关同在此页：默认 60 秒写一行汇总日志，只有打开诊断页时占用曲线才按秒刷新。
        // The aggregation period sits beside the switch: one summary line every 60 seconds by default, and the usage curves
        // refresh every second only while the diagnostics page is open.
        s_diag_items[1] = crimson::IntSlider(
            "Diagnostics.PeriodSeconds",
            PickByLang(lang_code, kSelfDiagPeriod, std::size(kSelfDiagPeriod), kSelfDiagPeriod[0].text),
            60, 10, 600, 10, "%d",
            PickByLang(lang_code, kSelfDiagPeriodDesc, std::size(kSelfDiagPeriodDesc), kSelfDiagPeriodDesc[0].text));
        s_diag_items[1].current_value = crimson::Value(static_cast<int>(cfg.diagnostics_period_seconds));
        s_diag_items[2] = crimson::IntSlider(
            "Diagnostics.CrashReportsPerType",
            PickByLang(lang_code, kReportLimit, std::size(kReportLimit), kReportLimit[0].text),
            cmm::thread_dump::kMaxReportsPerType, 1, cmm::thread_dump::kMaxReportsPerType, 1, "%d",
            PickByLang(lang_code, kReportLimitDesc, std::size(kReportLimitDesc), kReportLimitDesc[0].text));
        s_diag_items[2].current_value = crimson::Value(cfg.crash_reports_per_type);
        const auto& exportText = GetLogExportText(lang_code ? lang_code : "eng");
        // 紧凑性能叠加层：开关、角落、透明度与底色四行，开关关闭时不绘制也不采样。
        // The compact performance overlay takes four rows (switch, corner, opacity, colour); a closed switch neither draws nor samples.
        s_diag_items[3] = crimson::Toggle(
            "Diagnostics.CompactOverlay",
            PickByLang(lang_code, kSelfHudEnable, std::size(kSelfHudEnable), kSelfHudEnable[0].text),
            false,
            PickByLang(lang_code, kSelfHudEnableDesc, std::size(kSelfHudEnableDesc), kSelfHudEnableDesc[0].text));
        s_diag_items[3].current_value = crimson::Value(cfg.compact_overlay);
        // thread_local 选项数组：与 modes 相同，避免并发内容查询彼此覆盖选项文本
        // thread_local option array: same as modes, so concurrent content queries cannot overwrite each other's option text
        static thread_local const char* hudCorners[4]{};
        hudCorners[0] = PickByLang(lang_code, kSelfHudCornerTopLeft, std::size(kSelfHudCornerTopLeft), kSelfHudCornerTopLeft[0].text);
        hudCorners[1] = PickByLang(lang_code, kSelfHudCornerTopRight, std::size(kSelfHudCornerTopRight), kSelfHudCornerTopRight[0].text);
        hudCorners[2] = PickByLang(lang_code, kSelfHudCornerBottomLeft, std::size(kSelfHudCornerBottomLeft), kSelfHudCornerBottomLeft[0].text);
        hudCorners[3] = PickByLang(lang_code, kSelfHudCornerBottomRight, std::size(kSelfHudCornerBottomRight), kSelfHudCornerBottomRight[0].text);
        s_diag_items[4] = crimson::Item(CRIMSON_CONTROL_DROPDOWN, "Diagnostics.CompactOverlayCorner",
            PickByLang(lang_code, kSelfHudCorner, std::size(kSelfHudCorner), kSelfHudCorner[0].text), crimson::Value(0));
        s_diag_items[4].constraints.options = hudCorners;
        s_diag_items[4].constraints.option_count = 4;
        s_diag_items[4].current_value = crimson::Value(static_cast<int>(cfg.compact_overlay_corner));
        s_diag_items[5] = crimson::IntSlider("Diagnostics.CompactOverlayOpacity",
            PickByLang(lang_code, kSelfHudOpacity, std::size(kSelfHudOpacity), kSelfHudOpacity[0].text), 62, 20, 100, 1, "%d%%");
        s_diag_items[5].current_value = crimson::Value(static_cast<int>(cfg.compact_overlay_opacity));
        s_diag_items[6] = crimson::ColorRgb("Diagnostics.CompactOverlayColor",
            PickByLang(lang_code, kSelfHudColor, std::size(kSelfHudColor), kSelfHudColor[0].text),
            static_cast<std::uint8_t>((cfg.compact_overlay_rgb >> 16) & 0xFFu),
            static_cast<std::uint8_t>((cfg.compact_overlay_rgb >> 8) & 0xFFu),
            static_cast<std::uint8_t>(cfg.compact_overlay_rgb & 0xFFu));
        s_diag_items[6].current_value = crimson::Value(CrimsonColorRGBA{
            static_cast<std::uint8_t>((cfg.compact_overlay_rgb >> 16) & 0xFFu),
            static_cast<std::uint8_t>((cfg.compact_overlay_rgb >> 8) & 0xFFu),
            static_cast<std::uint8_t>(cfg.compact_overlay_rgb & 0xFFu), 255});
        s_diag_items[7] = crimson::Button("Diagnostics.ExportLogs", exportText.title,
            exportText.button, exportText.description);
        s_sections[7] = {
            "sec_self_diagnostics",
            PickByLang(lang_code, kSelfSecDiagPerformance, std::size(kSelfSecDiagPerformance), kSelfSecDiagPerformance[0].text),
            s_diag_items,
            std::size(s_diag_items)
        };
        out_content->sections = s_sections;
        out_content->section_count = 8;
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

    // "Diagnostics" 页：聚合周期、帧率/帧时间图表、逐层耗时图表与环境信息行
    // "Diagnostics" page: aggregation period, frame-rate and frame-time charts, per-layer cost charts and environment information rows
    if (std::strcmp(tab_key, "Diagnostics") == 0) {
        static thread_local CrimsonModSettingItem s_usage_items[2];
        static thread_local CrimsonModSettingItem s_frame_items[2];
        static thread_local std::vector<CrimsonModSettingItem> s_env_items;
        // 配置与宿主日志各自成组，每组只有一行路径。
        // Config and host logs each become their own group holding a single path row.
        static thread_local CrimsonModSettingItem s_file_items[2];
        static thread_local CrimsonModSection s_sections[6];
        static thread_local std::vector<CrimsonModSettingItem> s_layer_items;
        static thread_local std::vector<std::string> s_layer_keys;
        static thread_local std::vector<std::string> s_layer_titles;
        // 环境信息行的数值文本，按行顺序存放，指针在全部写入后才取用以免重新分配
        // Value text of the environment rows, kept in row order; pointers are taken after every push so reallocation cannot invalidate them
        static thread_local std::vector<std::string> s_env_values;
        // 图表配置只在缺失时挂接一次：重新 Set 会清空已有采样，曲线不应因翻页而重来。
        // Chart configs are attached once when missing: re-running Set would clear existing samples, so the curves must not restart just because the page was rebuilt.
        static thread_local CrimsonChartSeries s_fps_series{};
        static thread_local CrimsonChartSeries s_ms_series[2]{};
        static thread_local CrimsonChart s_fps_chart{};
        static thread_local CrimsonChart s_ms_chart{};
        static thread_local CrimsonChartSeries s_layer_series{};
        static thread_local CrimsonChart s_layer_chart{};
        // 页首两张占用曲线：内存与显存共用 GiB 轴，CPU 与 GPU 共用百分比轴。
        // The two usage curves at the top: memory and VRAM share a GiB axis, CPU and GPU share a percentage axis.
        static thread_local CrimsonChartSeries s_memory_series[4]{};
        static thread_local CrimsonChartSeries s_usage_series[4]{};
        static thread_local CrimsonChart s_memory_chart{};
        static thread_local CrimsonChart s_usage_chart{};

        const auto cfg = cmm::HostConfigStore::Instance().GetSnapshot();
        auto& diag = cmm::Diagnostics::Instance();
        auto& charts = cmm::ChartStore::Instance();
        bool layout_changed = false;

        if (!charts.Find(kSelfModId, "Diagnostics", "Diagnostics.FpsChart")) {
            s_fps_series.label = "FPS";
            s_fps_series.capacity = 120;
            s_fps_chart.struct_size = sizeof(CrimsonChart);
            s_fps_chart.kind = CRIMSON_CHART_AREA;
            s_fps_chart.flags = CRIMSON_CHART_FIXED_Y_MIN;
            s_fps_chart.height_rows = 3;
            s_fps_chart.y_min = 0.0f;
            s_fps_chart.value_format = "%.0f";
            s_fps_chart.series = &s_fps_series;
            s_fps_chart.series_count = 1;
            charts.Set(kSelfModId, "Diagnostics", "Diagnostics.FpsChart", &s_fps_chart, layout_changed);
        }
        if (!charts.Find(kSelfModId, "Diagnostics", "Diagnostics.MsChart")) {
            // 两条曲线：平均帧时间与窗口内最长帧时间，避免把最长值当成帧时间读数
            // Two series: the average frame time and the window's worst frame time, so the worst value is never mistaken for the frame time reading
            s_ms_series[0].label = "avg ms";
            s_ms_series[0].capacity = 120;
            s_ms_series[1].label = "worst ms";
            s_ms_series[1].capacity = 120;
            s_ms_chart.struct_size = sizeof(CrimsonChart);
            s_ms_chart.kind = CRIMSON_CHART_LINE;
            s_ms_chart.flags = CRIMSON_CHART_FIXED_Y_MIN;
            s_ms_chart.height_rows = 3;
            s_ms_chart.y_min = 0.0f;
            s_ms_chart.value_format = "%.2f";
            s_ms_chart.series = s_ms_series;
            s_ms_chart.series_count = 2;
            charts.Set(kSelfModId, "Diagnostics", "Diagnostics.MsChart", &s_ms_chart, layout_changed);
        }

        // 占用曲线只在诊断页可见时按秒推送，因此这里只挂接配置，采样由注册的占用回调完成。
        // The usage curves are pushed once per second only while this page is visible, so only their configuration is
        // attached here and the registered usage sink produces the samples.
        if (!charts.Find(kSelfModId, "Diagnostics", "Diagnostics.MemoryChart")) {
            // 四条曲线：整机内存与显存，加上游戏进程自己的内存与显存。
            // Four series: machine-wide memory and VRAM plus the game process's own share of each.
            s_memory_series[0].label = "RAM";
            s_memory_series[0].capacity = 120;
            s_memory_series[1].label = "VRAM";
            s_memory_series[1].capacity = 120;
            s_memory_series[2].label = "Game RAM";
            s_memory_series[2].capacity = 120;
            s_memory_series[3].label = "Game VRAM";
            s_memory_series[3].capacity = 120;
            s_memory_chart.struct_size = sizeof(CrimsonChart);
            s_memory_chart.kind = CRIMSON_CHART_LINE;
            s_memory_chart.flags = CRIMSON_CHART_SPLIT_SERIES;
            // [GameCSS] settingsview.css:60 .setting-button-item-wrap 按四个标准行容纳独立图表。
            // [GameCSS] settingsview.css:60 .setting-button-item-wrap supplies four standard row heights for independent plots.
            s_memory_chart.height_rows = 4;
            s_memory_chart.value_format = "%.1f GiB";
            s_memory_chart.series = s_memory_series;
            s_memory_chart.series_count = 4;
            charts.Set(kSelfModId, "Diagnostics", "Diagnostics.MemoryChart", &s_memory_chart, layout_changed);
        }
        if (!charts.Find(kSelfModId, "Diagnostics", "Diagnostics.UsageChart")) {
            // 每列独立展示整机或游戏进程的处理器使用率。
            // Each plot shows machine or game process utilization independently.
            s_usage_series[0].label = "CPU";
            s_usage_series[0].capacity = 120;
            s_usage_series[1].label = "GPU";
            s_usage_series[1].capacity = 120;
            s_usage_series[2].label = "Game CPU";
            s_usage_series[2].capacity = 120;
            s_usage_series[3].label = "Game GPU";
            s_usage_series[3].capacity = 120;
            s_usage_chart.struct_size = sizeof(CrimsonChart);
            s_usage_chart.kind = CRIMSON_CHART_LINE;
            s_usage_chart.flags = CRIMSON_CHART_FIXED_Y_MIN | CRIMSON_CHART_FIXED_Y_MAX | CRIMSON_CHART_SPLIT_SERIES;
            s_usage_chart.height_rows = 4;
            s_usage_chart.y_min = 0.0f;
            s_usage_chart.y_max = 100.0f;
            s_usage_chart.value_format = "%.0f%%";
            s_usage_chart.series = s_usage_series;
            s_usage_chart.series_count = 4;
            charts.Set(kSelfModId, "Diagnostics", "Diagnostics.UsageChart", &s_usage_chart, layout_changed);
        }

        // 每层一行图表：按已注册图层生成，渲染线程推送采样，没有采样的图层也会出现。
        // One chart row per layer: rows follow registered layers while samples arrive from the render thread, so a layer shows up before the page is opened and is never dropped just because it had no sample yet.
        const auto registeredLayers = cmm::ModRegistry::Instance().GetOverlayLayersSnapshot();
        std::vector<cmm::OverlayLayerTiming> layers;
        diag.SnapshotOverlay(&layers);
        const std::size_t drawnLayerCount = std::count_if(registeredLayers.begin(), registeredLayers.end(),
            [](const auto& layer) { return layer.enabled; });
        s_layer_items.clear();
        s_layer_keys.clear();
        s_layer_titles.clear();
        s_layer_items.reserve(registeredLayers.size() + 1);
        s_layer_keys.reserve(registeredLayers.size() + 1);
        s_layer_titles.reserve(registeredLayers.size() + 1);
        // 宿主自身菜单 UI 也占一行：它不是注册图层，但只有和模组层并排才看得出菜单本身的开销。
        // The host menu UI gets its own row: it is not a registered layer, yet its cost only means something next to the mod layers.
        const auto appendLayerRow = [&](const std::string& mod_id, const std::string& layer_id, const std::string& title) {
            s_layer_keys.push_back("Diagnostics.Layer:" + mod_id + ":" + layer_id);
            s_layer_titles.push_back(title);
            const std::string& chart_key = s_layer_keys.back();
            if (!charts.Find(kSelfModId, "Diagnostics", chart_key)) {
                s_layer_series.label = layer_id.c_str();
                s_layer_series.capacity = 120;
                s_layer_chart.struct_size = sizeof(CrimsonChart);
                s_layer_chart.kind = CRIMSON_CHART_AREA;
                s_layer_chart.flags = CRIMSON_CHART_FIXED_Y_MIN;
                s_layer_chart.height_rows = 2;
                s_layer_chart.y_min = 0.0f;
                s_layer_chart.value_format = "%.2f";
                s_layer_chart.series = &s_layer_series;
                s_layer_chart.series_count = 1;
                bool layer_layout_changed = false;
                charts.Set(kSelfModId, "Diagnostics", chart_key, &s_layer_chart, layer_layout_changed);
            }
            s_layer_items.push_back(crimson::LongText(chart_key.c_str(), s_layer_titles.back().c_str(), ""));
        };
        appendLayerRow(cmm::kHostModId, "host", kSelfDiagHostTitle);
        for (const auto& registered : registeredLayers) {
            if (!registered.enabled) continue;
            appendLayerRow(registered.mod_id, registered.layer_id,
                registered.display_name.empty()
                    ? registered.mod_id + " & " + registered.layer_id
                    : registered.display_name + " [" + registered.mod_id + "]");
        }
        if (drawnLayerCount == 0) {
            // 只有宿主行时补一行说明：模组侧确实没有可画的叠加层，而不是图表坏掉了
            // With only the host row present, one extra line explains that no mod layer is drawn rather than the chart being broken
            static thread_local CrimsonModSettingItem s_empty_item;
            s_empty_item = crimson::LongText(
                "Diagnostics.NoLayers",
                "",
                PickByLang(lang_code, kSelfDiagNoLayers, std::size(kSelfDiagNoLayers), kSelfDiagNoLayers[0].text));
            s_layer_items.push_back(s_empty_item);
        }

        const auto& env = cmm::GetEnvironmentSnapshot();
        const auto backend = cmm::hook::DxgiPresentHookEngine::Instance().GetBackendSnapshot();
        std::uint64_t frameIndex = 0;
        cmm::hook::DxgiPresentHookEngine::Instance().GetFrameStats(&frameIndex, nullptr, nullptr, nullptr);
        const std::string configPath = WideToUtf8(cmm::HostConfigStore::Instance().GetPath());
        const std::string logPath = WideToUtf8(cmm::GetLogFilePath());

        const auto& text = cmm::GetDiagnosticsText(lang_code ? lang_code : "eng");
        // 环境信息逐项成行：内存与显存已移到页首曲线，这里只保留不可量化的文字事实。
        // The environment entries become one row each: memory and VRAM moved to the curves at the top of the page, so only
        // text facts remain here.
        s_env_values.clear();
        s_env_values.reserve(12);
        s_env_values.push_back(std::format("{} & API {} B", CRIMSON_MOD_MENU_VERSION_STRING, sizeof(CrimsonModMenuApiV1)));
        s_env_values.push_back(env.game_exe.empty() ? std::string("--") : std::format("{} {}", env.game_exe, env.game_version));
        // 渲染器行用技术短名描述色彩模式，单行即可读，不依赖右栏截断。
        // The renderer row names the colour mode with its technical short form so one line stays readable without truncation.
        const char* colorModeName = backend.color_mode == 1 ? "scRGB" : backend.color_mode == 2 ? "HDR10" : "SDR";
        s_env_values.push_back(backend.bound
            ? std::format("{} {}x{} & {} & {:.0f} nits", backend.d3d12 ? "D3D12" : "D3D11",
                          backend.width, backend.height, colorModeName, backend.paper_white_nits)
            : std::string(text.disconnected));
        s_env_values.push_back(std::to_string(frameIndex));
        s_env_values.push_back(env.display_width
            ? std::format("{}x{}@{} Hz", env.display_width, env.display_height, env.display_refresh_hz)
            : std::string("--"));
        s_env_values.push_back(env.gpu.empty() ? std::string("--") : env.gpu);
        s_env_values.push_back(env.cpu.empty() ? std::string("--") : env.cpu);
        s_env_values.push_back(env.windows_version.empty() ? std::string("--") : env.windows_version);
        // 语言行分别报告游戏语言与 Windows 语言，两者不一致时一眼可见。
        // The language row reports the game language and the Windows language separately, so a mismatch is obvious at once.
        const std::string gameLanguage = cmm::I18nManager::DetectGameLanguageCode();
        const std::string windowsLanguage = cmm::I18nManager::ResolveSystemLanguageCode();
        s_env_values.push_back(std::format("{} {} & {} {}",
            text.labels[1], gameLanguage.empty() ? std::string("--") : gameLanguage,
            text.labels[8], windowsLanguage.empty() ? std::string("--") : windowsLanguage));
        s_env_values.push_back(std::format("{} {} & {} {}", cmm::ModRegistry::Instance().GetModCount(), text.mods,
                                           drawnLayerCount, text.layers));
        s_env_values.push_back(configPath.empty() ? std::string("--") : configPath);
        s_env_values.push_back(logPath.empty() ? std::string("--") : logPath);

        s_env_items.clear();
        s_env_items.reserve(s_env_values.size());
        // 文字类信息行：标题在左、数值在右；这些行只陈述事实，使用无圆点的纯文字徽章，避免每行多出一个点。
        // Text information rows put the title on the left and the value on the right; they only state facts, so a plain
        // badge without the status dot keeps every row free of an extra dot.
        const auto addBadge = [&](const char* key, const char* title, std::size_t value_index) {
            auto item = crimson::Item(CRIMSON_CONTROL_STATUS_BADGE, key, title,
                                      crimson::Value(s_env_values[value_index].c_str()));
            item.read_only = 1;
            item.constraints.status_tone = CRIMSON_STATUS_PLAIN;
            s_env_items.push_back(item);
        };
        addBadge(kSelfDiagEnvKeys[0], text.labels[0], 0);
        addBadge(kSelfDiagEnvKeys[1], text.labels[1], 1);
        addBadge(kSelfDiagEnvKeys[2], text.labels[2], 2);
        addBadge(kSelfDiagEnvKeys[3], text.labels[3], 3);
        addBadge(kSelfDiagEnvKeys[4], text.labels[4], 4);
        addBadge(kSelfDiagEnvKeys[5], text.labels[5], 5);
        addBadge(kSelfDiagEnvKeys[6], text.labels[6], 6);
        addBadge(kSelfDiagEnvKeys[7], text.labels[8], 7);
        addBadge(kSelfDiagEnvKeys[8], text.labels[9], 8);
        addBadge(kSelfDiagEnvKeys[9], text.labels[10], 9);
        // 配置文件与日志文件的路径移出环境组，各自成组：组名说明文件种类，组内只放路径本身。
        // The config and log paths leave the environment group and each get their own group: the header names the file
        // kind and the group contains the path alone.
        s_file_items[0] = crimson::LongText(kSelfDiagEnvKeys[10], "", s_env_values[10].c_str());
        s_file_items[1] = crimson::LongText(kSelfDiagEnvKeys[11], "", s_env_values[11].c_str());

        s_usage_items[0] = crimson::LongText(
            "Diagnostics.MemoryChart",
            PickByLang(lang_code, kSelfDiagMemoryChart, std::size(kSelfDiagMemoryChart), kSelfDiagMemoryChart[0].text),
            "");
        s_usage_items[1] = crimson::LongText(
            "Diagnostics.UsageChart",
            PickByLang(lang_code, kSelfDiagUsageChart, std::size(kSelfDiagUsageChart), kSelfDiagUsageChart[0].text),
            "");
        s_frame_items[0] = crimson::LongText(
            "Diagnostics.FpsChart",
            PickByLang(lang_code, kSelfDiagFpsChart, std::size(kSelfDiagFpsChart), kSelfDiagFpsChart[0].text),
            "");
        s_frame_items[1] = crimson::LongText(
            "Diagnostics.MsChart",
            PickByLang(lang_code, kSelfDiagMsChart, std::size(kSelfDiagMsChart), kSelfDiagMsChart[0].text),
            "");

        s_sections[0] = {
            "sec_self_diag_usage",
            PickByLang(lang_code, kSelfSecDiagUsage, std::size(kSelfSecDiagUsage), kSelfSecDiagUsage[0].text),
            s_usage_items,
            2
        };
        s_sections[1] = {
            "sec_self_diag_frame",
            PickByLang(lang_code, kSelfSecDiagFrame, std::size(kSelfSecDiagFrame), kSelfSecDiagFrame[0].text),
            s_frame_items,
            2
        };
        s_sections[2] = {
            "sec_self_diag_overlay",
            PickByLang(lang_code, kSelfSecDiagOverlay, std::size(kSelfSecDiagOverlay), kSelfSecDiagOverlay[0].text),
            s_layer_items.data(),
            static_cast<uint32_t>(s_layer_items.size())
        };
        s_sections[3] = {
            "sec_self_diag_environment",
            PickByLang(lang_code, kSelfDiagEnvironmentTitle, std::size(kSelfDiagEnvironmentTitle),
                       kSelfDiagEnvironmentTitle[0].text),
            s_env_items.data(),
            static_cast<uint32_t>(s_env_items.size())
        };
        s_sections[4] = {
            "sec_self_diag_config",
            text.labels[12],
            &s_file_items[0],
            1
        };
        s_sections[5] = {
            "sec_self_diag_log",
            text.labels[13],
            &s_file_items[1],
            1
        };
        out_content->sections = s_sections;
        out_content->section_count = 6;
        return 1;
    }

    // "About" 页：展示版本、作者、当前语言、已加载模组数、配置文件与日志路径，以及第三方开源依赖许可
    // "About" page: shows version, author, active language, loaded mod count, config file, log path, and open source licenses
    if (std::strcmp(tab_key, "About") == 0) {
        static thread_local std::string s_about_body;
        static thread_local CrimsonModSettingItem s_about_items[7];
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
            "{}: dofo7777, Daebak, Ahplla, Ratrider\n"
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
        static thread_local std::string s_open_btn, s_github_title, s_author_title, s_wiki_title, s_discord_title;
        auto& i18n = cmm::I18nManager::Instance();
        s_open_btn = i18n.GetTextForLanguage(activeCode, "cmm_about_open", "Open");
        s_github_title = i18n.GetTextForLanguage(activeCode, "cmm_about_link_github", "GitHub Repository");
        s_author_title = i18n.GetTextForLanguage(activeCode, "cmm_about_link_author", "Author Profile");
        s_wiki_title = i18n.GetTextForLanguage(activeCode, "cmm_about_link_wiki", "Wiki Documentation");
        s_discord_title = i18n.GetTextForLanguage(activeCode, "cmm_about_link_discord", "Discord Community");
        s_about_items[1] = crimson::LongText(
            "About.Info",
            "",
            s_about_body.c_str());
        s_about_items[2] = crimson::Button("About.LinkGitHub", s_github_title.c_str(), s_open_btn.c_str(),
            "https://github.com/dofo7777/Crimson-Mod-Menu");
        s_about_items[3] = crimson::Button("About.LinkAuthor", s_author_title.c_str(), s_open_btn.c_str(),
            "https://www.nexusmods.com/profile/dofo7777");
        s_about_items[4] = crimson::Button("About.LinkWiki", s_wiki_title.c_str(), s_open_btn.c_str(),
            "https://dofo7777.github.io/Crimson-Mod-Menu");
        s_about_items[5] = crimson::Button("About.LinkDiscord", s_discord_title.c_str(), s_open_btn.c_str(),
            "https://discord.gg/ddgbFyhcxB");
        s_about_sections[1] = {
            "sec_self_about",
            kSelfModName,
            &s_about_items[1],
            5
        };

        // 分区 3：许可与声明（包含 MIT 及 CDAL、BSX 的完整第三方许可）
        // Section 3: licenses and notices (mit terms plus full CDAL and BSX third-party licenses)
        s_about_items[6] = crimson::LongText(
            "About.Licenses",
            "",
            reinterpret_cast<const char*>(cmm_generated::kLicenses));
        s_about_sections[2] = {
            "sec_self_license",
            PickByLang(lang_code, kSelfSecLicenses, std::size(kSelfSecLicenses), "Licenses & Notices"),
            &s_about_items[6],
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
    if (std::strncmp(key, "Overlay.", 8) != 0) cmm::HostConfigStore::Instance().BeginMenuEdit();
    if (val->type == CRIMSON_VALUE_INT) {
        auto& config = cmm::HostConfigStore::Instance();
        if (std::strcmp(key, cmm::kHostRendererKey) == 0) {
            config.UpdateRenderer(static_cast<cmm::OverlayRendererMode>(val->int_val));
            return;
        }
        if (std::strcmp(key,"Appearance.MenuBackground")==0) { config.UpdateMenuBackground(static_cast<cmm::MenuBackgroundMode>(val->int_val)); return; }
        if (std::strcmp(key,"Appearance.MenuBackgroundOpacity")==0) { config.UpdateMenuBackgroundOpacity(static_cast<unsigned>(val->int_val)); return; }
        if (std::strcmp(key,"Appearance.RadialBackgroundOpacity")==0) { config.UpdateRadialBackgroundOpacity(static_cast<unsigned>(val->int_val)); return; }
        if (std::strcmp(key,"Appearance.AutoOpacityDark")==0) { config.UpdateAutoOpacityDark(static_cast<unsigned>(val->int_val)); return; }
        if (std::strcmp(key,"Appearance.AutoOpacityBright")==0) { config.UpdateAutoOpacityBright(static_cast<unsigned>(val->int_val)); return; }
        if (std::strcmp(key,"Appearance.AutoOpacityThreshold")==0) { config.UpdateAutoOpacityThreshold(static_cast<unsigned>(val->int_val)); return; }
    }
    if (val->type == CRIMSON_VALUE_BOOL) {
        auto& config = cmm::HostConfigStore::Instance();
        if (std::strcmp(key,"Appearance.AutoOpacityEnabled")==0) { config.UpdateAutoOpacityEnabled(val->bool_val != 0); return; }
    }
    if (std::strcmp(key, "Audio.Volume") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateUiSoundVolume(static_cast<unsigned>(val->int_val));
        return;
    }
    if (std::strcmp(key,"Notifications.Enabled")==0 && val->type==CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateToastsEnabled(val->bool_val!=0);
        return;
    }
    if (std::strcmp(key, "General.Language") == 0 && val->type == CRIMSON_VALUE_INT) {
        // 切换语言后刷新模组列表与自身标签，让界面立即重新本地化
        // After a language switch, refresh the mod list and the self tab so the UI re-localizes immediately
        ApplySelfLanguageIndex(val->int_val);
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab(kSelfModId, "");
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
            val->int_val == 0 ? cmm::GamepadIconStyle::Auto :
            val->int_val == 2 ? cmm::GamepadIconStyle::PlayStation : cmm::GamepadIconStyle::Xbox);
    // 自动保存开关变化：写回配置
    // Auto-save toggle changed: persist it to the config
    } else if (std::strcmp(key, "General.AutoSave") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateAutoSave(val->bool_val != 0);
    } else if (std::strcmp(key, "General.LoggingEnabled") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateLoggingEnabled(val->bool_val != 0);
        cmm::SetLoggingEnabled(val->bool_val != 0);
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
    // 性能诊断开关与聚合周期：写回配置并立即同步到诊断单例
    // Performance diagnostics switch and period: persist them and apply them to the diagnostics singleton right away
    } else if (std::strcmp(key, "Diagnostics.Enabled") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateDiagnosticsEnabled(val->bool_val != 0);
        // 页签列表随开关变化，必须重新查询宿主自己的标签集。
        // The tab list changes with the switch, so the host's own tab set has to be queried again.
        cmm::ModRegistry::Instance().RefreshTab(kSelfModId, "");
    } else if (std::strcmp(key, "Diagnostics.CrashReportsPerType") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateCrashReportsPerType(val->int_val);
    } else if (std::strcmp(key, "Diagnostics.PeriodSeconds") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateDiagnosticsPeriodSeconds(static_cast<unsigned>(val->int_val));
    // 紧凑性能叠加层：开关、角落、透明度与底色写回配置，下一帧即生效
    // Compact performance overlay: switch, corner, opacity and colour go straight to the config and apply next frame
    } else if (std::strcmp(key, "Diagnostics.CompactOverlay") == 0 && val->type == CRIMSON_VALUE_BOOL) {
        cmm::HostConfigStore::Instance().UpdateCompactOverlayEnabled(val->bool_val != 0);
    } else if (std::strcmp(key, "Diagnostics.CompactOverlayCorner") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateCompactOverlayCorner(static_cast<unsigned>(val->int_val));
    } else if (std::strcmp(key, "Diagnostics.CompactOverlayOpacity") == 0 && val->type == CRIMSON_VALUE_INT) {
        cmm::HostConfigStore::Instance().UpdateCompactOverlayOpacity(static_cast<unsigned>(val->int_val));
    } else if (std::strcmp(key, "Diagnostics.CompactOverlayColor") == 0 && val->type == CRIMSON_VALUE_COLOR) {
        const auto& color = val->color_val;
        cmm::HostConfigStore::Instance().UpdateCompactOverlayColor(
            (static_cast<unsigned>(color.r) << 16) | (static_cast<unsigned>(color.g) << 8) | color.b);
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
            cmm::ModRegistry::Instance().RefreshTab(kSelfModId, "Overlays");
        }
    }
}

void ShowLogExportResult(cmm::LogExportResult result) {
    const auto& text = GetLogExportText(cmm::I18nManager::Instance().GetActiveLanguage());
    const char* message = text.failed;
    switch (result) {
        case cmm::LogExportResult::Saved:
            cmm::LogInfo("Support log export completed");
            message = text.saved;
            break;
        case cmm::LogExportResult::Empty:
            cmm::LogInfo("Support log export found no log files");
            message = text.empty;
            break;
        case cmm::LogExportResult::Failed:
            cmm::LogWarn("Support log export failed");
            break;
    }
    CrimsonToast toast{};
    toast.struct_size = sizeof(toast);
    toast.style = CRIMSON_TOAST_SHORT;
    toast.duration_ms = 5000;
    toast.message = message;
    cmm::ModRegistry::Instance().ShowToast(kSelfModId, &toast);
}

// 关于页外链按钮回调：在后台浏览器线程异步打开仓库、作者主页、Wiki 与 Discord。
// About-page link button callback: opens repository, author profile, Wiki, and Discord asynchronously on the browser thread.
void SelfOnButtonClicked(const char* tab_key, const char* key, void*) {
    if (!tab_key || !key) return;
    if (std::strcmp(tab_key, "General") == 0 && std::strcmp(key, "Diagnostics.ExportLogs") == 0) {
        const auto lane = cmm::BackgroundLane::LogExport;
        if (!cmm::IsBackgroundLaneBusy(lane) &&
            !cmm::RunBackgroundTask(lane, cmm::BackgroundApartment::Mta, [module = g_self_module](bool) {
                auto result = cmm::LogExportResult::Failed;
                try {
                    result = cmm::ExportSupportLogs(module);
                } catch (...) {
                    // Present the same failure message for path and allocation errors.
                }
                ShowLogExportResult(result);
            })) {
            ShowLogExportResult(cmm::LogExportResult::Failed);
        }
        return;
    }
    if (std::strcmp(tab_key, "About") != 0) return;
    if (std::strcmp(key, "About.LinkGitHub") == 0) {
        cmm::OpenBrowserAsync(L"https://github.com/dofo7777/Crimson-Mod-Menu");
    } else if (std::strcmp(key, "About.LinkAuthor") == 0) {
        cmm::OpenBrowserAsync(L"https://www.nexusmods.com/profile/dofo7777");
    } else if (std::strcmp(key, "About.LinkWiki") == 0) {
        cmm::OpenBrowserAsync(L"https://dofo7777.github.io/Crimson-Mod-Menu");
    } else if (std::strcmp(key, "About.LinkDiscord") == 0) {
        cmm::OpenBrowserAsync(L"https://discord.gg/ddgbFyhcxB");
    }
}

// 宿主回调：把 General 页重置为默认配置
// Host callback: reset the General page to the default configuration
void SelfResetDefaults(const char* tab_key, void*) {
    if (!tab_key || std::strcmp(tab_key, "General") == 0) {
        cmm::HostConfigStore::Instance().BeginMenuEdit();
        cmm::HostConfigStore::Instance().ResetDefaults();
        cmm::SetLoggingEnabled(cmm::HostConfigStore::Instance().GetSnapshot().logging_enabled);
        ApplySelfLanguageIndex(0);
        SyncInputBindingsFromConfig(cmm::HostConfigStore::Instance().GetSnapshot());
        cmm::ModRegistry::Instance().RefreshModList();
        cmm::ModRegistry::Instance().RefreshTab(kSelfModId, "");
    }
}

// 宿主回调：批量接收配置条目并请求异步写盘
// Host callback: bulk-receive config entries and request async disk write
void SelfSaveConfig(const CrimsonModConfigEntry*, std::uint32_t, void*) {
    cmm::HostConfigStore::Instance().RequestMenuSave();
}

int SelfDiscardConfig(const char* const*, std::uint32_t, void*) {
    auto& store = cmm::HostConfigStore::Instance();
    if (!store.DiscardMenuEdits()) return 0;
    const auto cfg = store.GetSnapshot();
    cmm::SetLoggingEnabled(cfg.logging_enabled);
    ApplySelfLanguageIndex(cmm::I18nManager::FindLanguageOptionIndex(cfg.language_override));
    SyncInputBindingsFromConfig(cfg);
    cmm::ModRegistry::Instance().RefreshModList();
    cmm::ModRegistry::Instance().RefreshTab(kSelfModId, "");
    return 1;
}

// 注册宿主模组：加载配置、应用语言与热键、注册回调，然后启动叠加层
// Register the host mod: load the config, apply language and hotkeys, register callbacks, then start the overlay
void RegisterMenu() {
    // 把保存唤醒事件交给配置存储，有待保存内容时唤醒工作线程
    // Hand the save-wake event to the config store so it can wake the worker when a save is pending
    cmm::HostConfigStore::Instance().SetSaveWakeEvent(g_save_event);
    cmm::HostConfigStore::Instance().InitDefaultPath(g_self_module);
    const auto cfg = cmm::HostConfigStore::Instance().Load();
    cmm::SetLoggingEnabled(cfg.logging_enabled);
    // 在配置加载前已注册的模组也应用玩家保存的启停选择。
    // Mods that registered before the config was loaded also receive the player's stored enable choice.
    cmm::ModRegistry::Instance().ApplyStoredModEnabledStates();
    ApplySelfLanguageIndex(cmm::I18nManager::FindLanguageOptionIndex(cfg.language_override));
    SyncInputBindingsFromConfig(cfg);

    // 填写注册结构体；ABI 版本号必须与宿主一致
    // Fill the registration struct; the ABI version must match the host
    CrimsonModRegistration reg{};
    reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
    reg.struct_size = sizeof(reg);
    reg.mod_id = kSelfModId;
    reg.fallback_name = kSelfModName;
    reg.mod_version = CRIMSON_MOD_MENU_VERSION_STRING;
    reg.mod_author = "dofo7777, Daebak, Ahplla, Ratrider";
    reg.has_homepage = 0;
    reg.get_mod_info = &SelfGetModInfo;
    reg.get_tabs = &SelfGetTabs;
    reg.get_tab_content = &SelfGetTabContent;
    reg.get_homepage = &SelfGetHomepage;
    reg.on_custom_row_render = &SelfRenderCustomRow;
    reg.on_custom_row_input = &SelfCustomRowInput;
    reg.on_custom_row_exit = &SelfCustomRowExit;
    reg.on_setting_changed = &SelfOnSettingChanged;
    reg.on_button_clicked = &SelfOnButtonClicked;
    reg.reset_defaults = &SelfResetDefaults;
    reg.on_save_config = &SelfSaveConfig;
    if (cmm::ModRegistry::Instance().RegisterMod(&reg))
        cmm::ModRegistry::Instance().SetDiscardCallback(kSelfModId, &SelfDiscardConfig, nullptr);

    // 性能诊断的图表采样：直接写进诊断页的两条曲线；菜单关闭时渲染线程仍会推送，曲线因此保持连续。
    // Chart sink for performance diagnostics: writes straight into the two Diagnostics-page curves; the render thread keeps pushing while the menu is closed, so the curves stay continuous.
    cmm::Diagnostics::Instance().SetChartSink([](float average_fps, float average_ms, float worst_ms) {
        auto& charts = cmm::ChartStore::Instance();
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.FpsChart", 0, average_fps);
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.MsChart", 0, average_ms);
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.MsChart", 1, worst_ms);
    });
    // 逐层耗时曲线：图表键与诊断页的图层行同构，未打开过诊断页时 Push 自动失败，不会拖慢渲染
    // Per-layer cost curves: chart keys mirror the layer rows on the diagnostics page; pushes fail harmlessly while that page has never been built, so rendering never slows down
    cmm::Diagnostics::Instance().SetOverlaySink([](const char* mod_id, const char* layer_id, float milliseconds) {
        std::string key = "Diagnostics.Layer:";
        key += mod_id ? mod_id : "";
        key += ':';
        key += layer_id ? layer_id : "";
        cmm::ChartStore::Instance().Push(kSelfModId, "Diagnostics", key, 0, milliseconds);
    });

    // 占用曲线的采样：只在菜单打开且诊断页可见时按秒触发后台异步采样并读取缓存推送，绝不在渲染线程阻塞执行 PDH 查询。
    // Usage curve sampling: only while the menu is open on the diagnostics page, trigger async background sampling and push cached snapshots so the render thread never blocks on PDH queries.
    cmm::Diagnostics::Instance().SetUsageSink([] {
        if (!cmm::Overlay::Instance().IsOpen() ||
            !cmm::ModRegistry::Instance().IsTabVisible(kSelfModId, "Diagnostics")) return;
        cmm::RequestLiveMetricsSample();
        cmm::LiveMemoryUsage memory{};
        cmm::LiveUsage usage{};
        if (!cmm::ReadCachedLiveMetrics(&memory, &usage)) return;
        auto& charts = cmm::ChartStore::Instance();
        // 图表轴为 GiB，因此 MiB 读数在这里换算，避免把大数字塞进曲线标签。
        // The chart axis is GiB, so MiB readings are converted here instead of pushing huge numbers into the labels.
        constexpr float kMibPerGib = 1024.0f;
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.MemoryChart", 0,
                    static_cast<float>(memory.ram_used_mib) / kMibPerGib);
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.MemoryChart", 1,
                    static_cast<float>(memory.vram_used_mib) / kMibPerGib);
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.MemoryChart", 2,
                    static_cast<float>(memory.process_ram_used_mib) / kMibPerGib);
        charts.Push(kSelfModId, "Diagnostics", "Diagnostics.MemoryChart", 3,
                    static_cast<float>(memory.process_vram_used_mib) / kMibPerGib);
        if (usage.cpu_available)
            charts.Push(kSelfModId, "Diagnostics", "Diagnostics.UsageChart", 0, usage.cpu_percent);
        if (usage.gpu_available)
            charts.Push(kSelfModId, "Diagnostics", "Diagnostics.UsageChart", 1, usage.gpu_percent);
        if (usage.process_cpu_available)
            charts.Push(kSelfModId, "Diagnostics", "Diagnostics.UsageChart", 2, usage.process_cpu_percent);
        if (usage.process_gpu_available)
            charts.Push(kSelfModId, "Diagnostics", "Diagnostics.UsageChart", 3, usage.process_gpu_percent);
    });

    // 启动 DXGI Present 叠加层；失败只记录警告，不致命
    // Start the DXGI Present overlay; failure is only logged as a warning, not fatal
    if (!cmm::Overlay::Instance().Start(g_self_module)) {
        cmm::LogWarn("DXGI Present overlay failed to start");
    }
}

// 只认游戏进程：ASI 加载器会把同目录模块一并注入 Crashpad 等子进程，只有真正的游戏 EXE 才允许
// 创建日志、扫描模块或安装钩子，否则辅助进程里会多出一整套宿主。
// Only the game process counts: an ASI loader injects neighbouring modules into Crashpad and similar helper
// processes as well, and only the real game EXE may create logs, scan modules or install hooks.
constexpr wchar_t kGameExeName[] = L"CrimsonDesert.exe";

// 测试与诊断需要在不叫游戏名的进程里驱动宿主；只有显式设置这个变量才放行
// Tests and diagnostics need to drive the host from a process with another name, so an explicit variable lets
// them through and nothing else does
constexpr wchar_t kAllowNonGameProcessVar[] = L"CMM_ALLOW_NON_GAME_PROCESS";

bool InsideGameProcess() {
    if (GetEnvironmentVariableW(kAllowNonGameProcessVar, nullptr, 0) > 0) return true;
    std::array<wchar_t, 32768> path{};
    const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return false;
    const wchar_t* name = path.data();
    for (const wchar_t* cursor = path.data(); *cursor; ++cursor) {
        if (*cursor == L'\\' || *cursor == L'/') name = cursor + 1;
    }
    return _wcsicmp(name, kGameExeName) == 0;
}

// 后台工作线程主体：获取自保持引用，安装崩溃处理与日志系统，注册菜单后进入事件循环
// Worker thread body: take the self-pin, install the crash handler and logging, register the menu, then run the event loop
DWORD RunMenuBody() {
    // 自保持引用移到工作线程获取：DllMain 不再持有需要手工平衡的引用，任何加载失败路径都不会遗留引用
    // Take the self-pin on the worker thread: DllMain no longer holds a reference needing manual balancing, so no load-failure path leaks one
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCWSTR>(&DllMain), &pinned) || !pinned) {
        cmm::LogError("self_pin_acquire_failed=1; unload_safe=0");
        return 1;
    }
    g_self_pin_module = pinned;
    // 不是游戏进程：立即结束初始化线程，日志、崩溃处理、钩子与扫描一概不碰
    // Not the game process: end the initialization thread at once, touching no log, crash handler, hook or scan
    if (!InsideGameProcess()) {
        return 0;
    }
    cmm::InitLog(g_self_module);
    cmm::InstallCrashHandler([] { return cmm::Overlay::Instance().GetGameWindow(); });
    if (!cmm::StartCallbackWatchdog()) {
        cmm::LogWarn("Callback watchdog unavailable; elapsed time will only be checked when callbacks return");
    }
    cmm::InitializeSystemFonts();
    // 淬火挂起掩码：记录仍阻塞卸载的子系统，供关闭入口重试并决定是否释放自保持引用
    // Pending-quiesce mask: records the subsystems still blocking unload, so the close entry can retry them and decide on the self-pin release
    unsigned quiesce_pending = 0;
    // 先等待 150ms 让宿主完成初始化再注册；超时则跳过，避免卡死宿主加载
    // Wait 150 ms for the host to finish initializing before registering; skip on timeout so the host load is never blocked
    if (WaitForSingleObject(g_stop_event, 150) == WAIT_TIMEOUT) {
        RegisterMenu();
        cmm::bsx_lua::Start();
        HANDLE wait_handles[2] = { g_stop_event, g_save_event };
        unsigned retries = 0;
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
            if (res == WAIT_OBJECT_0 + 1) retries = 3;
            if (retries && (res == WAIT_OBJECT_0 + 1 || res == WAIT_TIMEOUT)) {
                // 首次尝试后沿用五秒定时器，最多重试两次。
                // Initial attempt plus up to two retries on the existing five-second timer.
                --retries;
                if (cmm::HostConfigStore::Instance().FlushPendingSave()) retries = 0;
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
        cmm::bsx_lua::Stop();
        // 最后一次落盘单独检查返回值：失败只记录错误，配置丢失不与"是否允许卸载"耦合
        // Check the final flush return value on its own: failure is only logged; a config loss is never coupled to unload safety
        if (!cmm::HostConfigStore::Instance().FlushPendingSave()) {
            cmm::LogError("final_config_flush_failed=1; pending config changes may be lost");
        }
        // 子系统停止失败不再跳过后续独立清理，只把阻塞项累积进淬火挂起掩码
        // A failing subsystem no longer skips the remaining independent cleanups; it only accumulates into the pending-quiesce mask
        if (!cmm::Overlay::Instance().Stop()) {
            cmm::LogError("shutdown_not_quiescent=1; self_pin_retained=1; unload_safe=0");
            quiesce_pending |= kQuiesceOverlay;
        }
    }
    cmm::StopCallbackWatchdog();
    if (!cmm::hook::ManagedHookManager::Instance().Shutdown()) {
        cmm::LogError("managed_hooks_shutdown_failed=1; self_pin_retained=1");
        quiesce_pending |= kQuiesceHooks;
    }
    cmm::scanner::ResetScannerCaches();
    cmm::ModLogStore::Instance().Shutdown();
    cmm::ShutdownModuleInventory();
    if (!cmm::UninstallCrashHandler()) {
        cmm::LogError("crash_dump_worker_pending=1; self_pin_retained=1");
        quiesce_pending |= kQuiesceCrashHandler;
    }
    cmm::ShutdownLog();
    // 与 CrimsonRoute 对齐：退出码只反映是否淬火，清理进度由显式关闭入口独立推进并可重试
    // Align with CrimsonRoute: the exit code only reports quiescence; cleanup progress is driven and retried by the explicit close entry
    g_quiesce_pending.store(quiesce_pending, std::memory_order_release);
    return quiesce_pending == 0 ? 0 : 1;
}

// 线程入口异常围栏：任何 C++ 异常都不能越过线程边界，退出码与完成状态由这里统一发布
// Thread-entry exception fence: no C++ exception may cross the thread boundary; the exit code and completion flag are published uniformly here
DWORD WINAPI RunMenu(void*) {
    DWORD code = 1;
    try {
        code = RunMenuBody();
    } catch (...) {
        // 异常兜底：全部淬火位置挂起并保留自保持引用，由关闭入口尽力重试，避免卸载半初始化状态
        // Exception backstop: keep every quiesce bit pending and retain the self-pin, so the close entry retries best-effort instead of unloading a half-initialized state
        try {
            cmm::LogError("worker_exception=1; unload_safe=0");
        } catch (...) {
            // 日志本身失败也不能影响完成状态的发布
            // A failing log must not prevent the completion state from being published
        }
        g_quiesce_pending.store(kQuiesceAll, std::memory_order_release);
    }
    g_worker_exit_code.store(code, std::memory_order_release);
    g_worker_finished.store(true, std::memory_order_release);
    return code;
}

} // 匿名命名空间在此结束
// English: end of anonymous namespace

// 导出的关闭接口：按 CrimsonRoute 限时热关闭协议等待初始化线程；清理进度与"是否允许卸载"解耦，失败项可重试
// Exported close interface: wait for the init thread under the CrimsonRoute bounded shutdown protocol; cleanup progress is decoupled from unload safety and failed items can be retried
extern "C" CRIMSON_HOST_API void CrimsonModMenu_Shutdown() {
    // 整个关闭流程串行化：并发调用排队执行，每个句柄最多关闭一次，杜绝双重 CloseHandle 与双重 FreeLibrary
    // Serialize the whole close path: concurrent callers queue up and each handle is closed at most once, preventing double CloseHandle and double FreeLibrary
    std::lock_guard<std::mutex> lock(g_shutdown_mutex);
    if (g_stop_event) SetEvent(g_stop_event);
    const HANDLE worker = g_worker;
    if (worker) {
        // 工作线程仍在运行：本次只发停止信号，句柄留待下次调用处理
        // Worker still running: only signal stop this round and leave the handles for a later call
        if (WaitForSingleObject(worker, 30000) != WAIT_OBJECT_0) return;
        if (!g_worker_finished.load(std::memory_order_acquire)) return;
        // 线程已退出：先把保存唤醒事件从配置存储摘除，再统一回收句柄；清理不再受退出码阻碍
        // Thread exited: detach the save-wake event from the config store, then reclaim the handles; cleanup is no longer blocked by the exit code
        cmm::HostConfigStore::Instance().SetSaveWakeEvent(nullptr);
        g_worker = nullptr;
        CloseHandle(worker);
        if (g_stop_event) {
            const HANDLE handle = g_stop_event;
            g_stop_event = nullptr;
            CloseHandle(handle);
        }
        if (g_save_event) {
            const HANDLE handle = g_save_event;
            g_save_event = nullptr;
            CloseHandle(handle);
        }
    }
    // 淬火未完成：重试可独立重试的子系统；叠加层 Stop 是一次性语义，对它重试需要叠加层模块改动（跨模块依赖）
    // Quiesce incomplete: retry the independently retryable subsystems; overlay Stop is one-shot, so retrying it needs an overlay-module change (cross-module dependency)
    unsigned pending = g_quiesce_pending.load(std::memory_order_acquire);
    if ((pending & kQuiesceHooks) && cmm::hook::ManagedHookManager::Instance().Shutdown())
        pending &= ~kQuiesceHooks;
    if ((pending & kQuiesceCrashHandler) && cmm::UninstallCrashHandler())
        pending &= ~kQuiesceCrashHandler;
    g_quiesce_pending.store(pending, std::memory_order_release);
    // 只有确认淬火才释放自保持引用；先存本地并置空全局，释放后不再访问任何全局量
    // Release the self-pin only once quiescent; snapshot it locally and null the global first so no global is touched after the release
    if (pending == 0) {
        const HMODULE pin = g_self_pin_module;
        g_self_pin_module = nullptr;
        if (pin) FreeLibrary(pin);
    }
}

// DLL 入口：只保存模块句柄、创建事件与初始化线程；MinHook、绘制和卸载均不在加载器锁内执行
// DLL entry point: only stores the module handle and creates the events plus the init thread; MinHook, drawing and unloading never run under the loader lock
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    // 进程附加：保存模块句柄、禁用线程库调用，并创建停止/保存事件
    // Process attach: store the module handle, disable thread-library calls, and create the stop/save events
    if (reason == DLL_PROCESS_ATTACH) {
        g_self_module = module;
        DisableThreadLibraryCalls(module);
        g_worker_finished.store(false, std::memory_order_release);
        g_worker_exit_code.store(1, std::memory_order_release);
        g_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        g_save_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        // 事件创建失败：关闭并置空已创建的句柄再返回 FALSE，避免后续 DETACH 操作陈旧句柄
        // Event creation failed: close and null the handles already created before returning FALSE, so a later DETACH never touches stale handles
        if (!g_stop_event || !g_save_event) {
            if (g_stop_event) {
                CloseHandle(g_stop_event);
                g_stop_event = nullptr;
            }
            if (g_save_event) {
                CloseHandle(g_save_event);
                g_save_event = nullptr;
            }
            return FALSE;
        }
        // 线程创建仍留在 DllMain 内：ASI 加载模型没有加载器锁外的显式初始化入口，移出需要加载器配合，属架构级改动（延后项）。
        // Thread creation stays in DllMain: the ASI loading model offers no explicit init entry outside the loader lock, so moving it out requires loader cooperation (architecture-level, deferred).
        // 微软文档允许入口在不同步等待新线程时调用 CreateThread；本入口从不等待 g_worker，经典 loader-lock 死锁环因此不成立。
        // Microsoft docs allow CreateThread when the entry point never synchronizes with the new thread; this entry never waits on g_worker, so the classic loader-lock deadlock cycle cannot form.
        g_worker = CreateThread(nullptr, 0, RunMenu, nullptr, 0, nullptr);
        // 线程创建失败：自保持引用尚未获取（已移到工作线程），关闭并置空事件后直接拒绝加载，不遗留任何引用
        // Thread creation failed: the self-pin has not been taken yet (it moved to the worker), so closing and nulling the events and refusing the load leaves no reference behind
        if (!g_worker) {
            CloseHandle(g_stop_event);
            CloseHandle(g_save_event);
            g_stop_event = nullptr;
            g_save_event = nullptr;
            g_worker_exit_code.store(1, std::memory_order_release);
            g_worker_finished.store(true, std::memory_order_release);
            return FALSE;
        }
    // 进程分离只设置停止信号；显式关闭入口负责卸载、排空和释放 GPU 资源
    // Process detach only sets the stop signal; the explicit close entry handles unhooking, draining and GPU release
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_stop_event) SetEvent(g_stop_event);
        if (reserved == nullptr && g_worker &&
            g_worker_finished.load(std::memory_order_acquire)) {
            const HANDLE worker = g_worker;
            g_worker = nullptr;
            CloseHandle(worker);
        }
    }
    return TRUE;
}
