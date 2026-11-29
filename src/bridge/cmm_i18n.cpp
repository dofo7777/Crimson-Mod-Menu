// Crimson Mod Menu 内置国际化（i18n）实现：语言代码规范化、系统语言解析与内置多语言文案表
// Crimson Mod Menu built-in i18n implementation: language-code normalization, system-locale resolution, and the built-in localization table
#include "cmm_i18n.h"

#include <windows.h>

#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace cmm {
// 匿名命名空间：仅本编译单元可见的内部数据与工具
// Anonymous namespace: internal data and helpers visible only in this translation unit
namespace {

// 规范化语言代码：去掉首尾空白、'_' 转 '-'、ASCII 转小写
// Normalize a language code: trim blanks, map '_' to '-', lowercase ASCII
std::string NormalizeLang(std::string_view code) {
    while (!code.empty() && (code.front() == ' ' || code.front() == '\t')) code.remove_prefix(1);
    while (!code.empty() && (code.back() == ' ' || code.back() == '\t')) code.remove_suffix(1);
    std::string out(code);
    for (char& c : out) {
        if (c == '_') c = '-';
        else c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

// 菜单可选的 16 种语言（含 Auto）：code 为规范代码，native_name 为母语名称
// The 16 selectable languages (including Auto): code is the canonical code, native_name the endonym
constexpr std::array<LanguageDescriptor, 16> kSupportedLanguages = {{
    { "Auto",   "Auto" },
    { "zho-cn", "简体中文" },
    { "zho-tw", "繁體中文" },
    { "eng",    "English" },
    { "kor",    "한국어" },
    { "jpn",    "日本語" },
    { "ger",    "Deutsch" },
    { "fre",    "Français" },
    { "spa-es", "Español (España)" },
    { "spa-mx", "Español (México)" },
    { "por-br", "Português (Brasil)" },
    { "rus",    "Русский" },
    { "ita",    "Italiano" },
    { "pol",    "Polski" },
    { "tur",    "Türkçe" },
    { "ara",    "العربية" }
}};

// 游戏支持的全部 15 种语言代码（顺序与 kBuiltinRows 各行的语言列一一对应）
// All 15 language codes supported by the game (order matches the per-language columns of kBuiltinRows)
constexpr std::array<const char*, 15> kGameLangs = {
    "eng", "zho-cn", "zho-tw", "kor", "jpn",
    "ger", "fre", "spa-es", "spa-mx", "por-br",
    "rus", "ita", "pol", "tur", "ara"
};

// 一行内置文案：key + 按 kGameLangs 顺序排列的 15 种语言文本（第 0 列同时用作 "default"）
// One built-in string row: key + 15 texts ordered like kGameLangs (column 0 doubles as "default")
struct BuiltinL10nRow {
    const char* key;
    std::array<const char*, 15> texts;
};

// 内置多语言文案总表：菜单 UI 用到的全部键
// Master table of built-in localized strings for every key used by the menu UI
constexpr BuiltinL10nRow kBuiltinRows[] = {
    { "cmm_font_auto", { "Automatic", "自动", "自動", "자동", "自動", "Automatisch", "Automatique", "Automática", "Automática", "Automática", "Автоматически", "Automatico", "Automatycznie", "Otomatik", "تلقائي" } },
    { "cmm_font_game", { "Game font", "游戏字体", "遊戲字型", "게임 글꼴", "ゲームのフォント", "Spielschrift", "Police du jeu", "Fuente del juego", "Fuente del juego", "Fonte do jogo", "Шрифт игры", "Carattere del gioco", "Czcionka gry", "Oyun yazı tipi", "خط اللعبة" } },
    { "cmm_font_search", { "Search fonts", "搜索字体", "搜尋字型", "글꼴 검색", "フォントを検索", "Schriftarten suchen", "Rechercher une police", "Buscar fuentes", "Buscar fuentes", "Buscar fontes", "Поиск шрифтов", "Cerca caratteri", "Szukaj czcionek", "Yazı tipi ara", "البحث عن الخطوط" } },
    { "cmm_font_preview", { "The quick brown fox jumps over the lazy dog.", "敏捷的棕色狐狸跃过懒狗。", "敏捷的棕色狐狸躍過懶狗。", "빠른 갈색 여우가 게으른 개를 뛰어넘습니다.", "すばしっこい茶色のキツネが怠け者の犬を飛び越える。", "Der flinke braune Fuchs springt über den faulen Hund.", "Le rapide renard brun saute par-dessus le chien paresseux.", "El veloz zorro marrón salta sobre el perro perezoso.", "El veloz zorro café salta sobre el perro perezoso.", "A rápida raposa marrom salta sobre o cão preguiçoso.", "Быстрая коричневая лиса перепрыгивает через ленивую собаку.", "La veloce volpe marrone salta sopra il cane pigro.", "Szybki brązowy lis przeskakuje nad leniwym psem.", "Hızlı kahverengi tilki tembel köpeğin üzerinden atlar.", "يقفز الثعلب البني السريع فوق الكلب الكسول." } },
    {
        "cmm_tab_mod_menu",
        {
            "Mod Menu", "模组菜单", "模組選單", "모드 메뉴", "MODメニュー",
            "Mod-Menü", "Menu des mods", "Menú de mods", "Menú de mods", "Menu de Mods",
            "Меню модов", "Menu mod", "Menu modów", "Mod Menüsü", "قائمة التعديلات"
        }
    },
    {
        "cmm_tab_home",
        {
            "Home", "主页", "主頁", "홈", "ホーム",
            "Startseite", "Accueil", "Inicio", "Inicio", "Início",
            "Главная", "Home", "Strona główna", "Ana Sayfa", "الرئيسية"
        }
    },
    {
        "cmm_lang_auto",
        {
            "Auto", "自动", "自動", "자동", "自動",
            "Automatisch", "Automatique", "Automático", "Automático", "Automático",
            "Авто", "Automatico", "Automatyczny", "Otomatik", "تلقائي"
        }

    },
    {
        "cmm_val_on",
        {
            "ON", "开启", "開啟", "켜짐", "オン",
            "EIN", "OUI", "SÍ", "SÍ", "LIGADO",
            "ВКЛ", "SÌ", "WŁ.", "AÇIK", "تشغيل"
        }
    },
    {
        "cmm_val_off",
        {
            "OFF", "关闭", "關閉", "꺼짐", "オフ",
            "AUS", "NON", "NO", "NO", "DESLIGADO",
            "ВЫКЛ", "NO", "WYŁ.", "KAPALI", "إيقاف"
        }
    },
    {
        "cmm_btn_trigger",
        {
            "Run", "执行", "執行", "실행", "実行",
            "Ausführen", "Exécuter", "Ejecutar", "Ejecutar", "Executar",
            "Выполнить", "Esegui", "Uruchom", "Çalıştır", "تشغيل"
        }
    },
    {
        "cmm_val_unbound",
        {
            "Unbound", "未绑定", "未綁定", "지정 안 됨", "未設定",
            "Nicht belegt", "Non assigné", "Sin asignar", "Sin asignar", "Não atribuído",
            "Не назначено", "Non assegnato", "Nieprzypisano", "Atanmadı", "غير معيّن"
        }
    },
    {
        "cmm_val_empty",
        {
            "(Empty)", "（空）", "（空）", "(비어 있음)", "（空）",
            "(Leer)", "(Vide)", "(Vacío)", "(Vacío)", "(Vazio)",
            "(Пусто)", "(Vuoto)", "(Puste)", "(Boş)", "(فارغ)"
        }
    },
    {
        "cmm_val_selected_count",
        {
            "Selected: ", "已选：", "已選：", "선택됨: ", "選択済み：",
            "Ausgewählt: ", "Sélectionnés : ", "Seleccionados: ", "Seleccionados: ", "Selecionados: ",
            "Выбрано: ", "Selezionati: ", "Wybrano: ", "Seçilen: ", "المحدد: "
        }
    },
    {
        "cmm_label_default",
        {
            "Default: ", "默认值：", "預設值：", "기본값: ", "初期値: ",
            "Standard: ", "Par défaut : ", "Predeterminado: ", "Predeterminado: ", "Padrão: ",
            "По умолчанию: ", "Predefinito: ", "Domyślnie: ", "Varsayılan: ", "الافتراضي: "
        }
    },
    {
        "cmm_key_select",
        {
            "Select", "选择", "選擇", "선택", "選択",
            "Auswählen", "Sélectionner", "Seleccionar", "Seleccionar", "Selecionar",
            "Выбрать", "Seleziona", "Wybierz", "Seç", "تحديد"
        }
    },
    {
        "cmm_key_restore",
        {
            "Restore", "恢复默认", "恢復預設", "기본값 복원", "初期設定",
            "Zurücksetzen", "Réinitialiser", "Restablecer", "Restablecer", "Restaurar",
            "Сбросить", "Ripristina", "Przywróć", "Sıfırla", "استعادة"
        }
    },
    {
        "cmm_key_save",
        {
            "Save", "保存", "儲存", "저장", "保存",
            "Speichern", "Enregistrer", "Guardar", "Guardar", "Salvar",
            "Сохранить", "Salva", "Zapisz", "Kaydet", "حفظ"
        }
    },
    {
        "cmm_key_back",
        {
            "Back", "返回", "返回", "뒤로", "戻る",
            "Zurück", "Retour", "Volver", "Volver", "Voltar",
            "Назад", "Indietro", "Wróć", "Geri", "رجوع"
        }
    },
    {
        "cmm_key_close",
        {
            "Close", "关闭", "關閉", "닫기", "閉じる",
            "Schließen", "Fermer", "Cerrar", "Cerrar", "Fechar",
            "Закрыть", "Chiudi", "Zamknij", "Kapat", "إغلاق"
        }
    },
    {
        "cmm_key_clear",
        {
            "Clear", "清除", "清除", "초기화", "クリア",
            "Löschen", "Effacer", "Borrar", "Borrar", "Limpar",
            "Очистить", "Cancella", "Wyczyść", "Temizle", "مسح"
        }
    },
    {
        "cmm_key_cancel",
        {
            "Cancel", "取消", "取消", "취소", "キャンセル",
            "Abbrechen", "Annuler", "Cancelar", "Cancelar", "Cancelar",
            "Отмена", "Annulla", "Anuluj", "İptal", "إلغاء"
        }
    },
    {
        "cmm_key_confirm",
        {
            "Confirm", "确认", "確認", "확인", "決定",
            "Bestätigen", "Confirmer", "Confirmar", "Confirmar", "Confirmar",
            "Подтвердить", "Conferma", "Zatwierdź", "Onayla", "تأكيد"
        }
    },
    {
        "cmm_key_newline",
        {
            "Newline", "换行", "換行", "줄바꿈", "改行",
            "Zeilenumbruch", "Nouvelle ligne", "Nueva línea", "Nueva línea", "Nova linha",
            "Новая строка", "Nuova riga", "Nowa linia", "Yeni Satır", "سطر جديد"
        }
    },
    {
        "cmm_key_reorder",
        {
            "Reorder", "调整顺序", "調整順序", "순서 변경", "順序変更",
            "Reihenfolge", "Réorganiser", "Reordenar", "Reordenar", "Reordenar",
            "Порядок", "Riordina", "Kolejność", "Sırala", "إعادة الترتيب"
        }
    },
    {
        "cmm_key_toggle",
        {
            "Toggle", "切换开关", "切換開關", "전환", "切替",
            "Umschalten", "Basculer", "Alternar", "Alternar", "Alternar",
            "Переключить", "Attiva/Disattiva", "Przełącz", "Değiştir", "تبديل"
        }
    },
    {
        "cmm_vk_input",
        {
            "Input", "输入", "輸入", "입력", "入力",
            "Eingeben", "Saisir", "Introducir", "Introducir", "Inserir",
            "Ввести", "Inserisci", "Wpisz", "Gir", "إدخال"
        }
    },
    {
        "cmm_vk_backspace",
        {
            "Backspace", "退格", "退格", "지우기", "削除",
            "Löschen", "Effacer", "Borrar", "Borrar", "Apagar",
            "Удалить", "Cancella", "Usuń", "Sil", "مسح"
        }
    },
    {
        "cmm_vk_space",
        {
            "Space", "空格", "空白", "공백", "空白",
            "Leer", "Espace", "Espacio", "Espacio", "Espaço",
            "Пробел", "Spazio", "Spacja", "Boşluk", "مسافة"
        }
    },
    {
        "cmm_vk_shift",
        {
            "Shift", "大小写", "大小寫", "대소문자", "大文字",
            "Umschalt", "Maj", "Mayús", "Mayús", "Maiúsc.",
            "Регистр", "Maiusc", "Shift", "Büyük/Küçük", "حالة الأحرف"
        }
    },
    {
        "cmm_keybind_listening",
        {
            "Listening...", "等待按键...", "等待按鍵...", "입력 대기 중...", "入力待機中...",
            "Warte auf Eingabe...", "En attente...", "Esperando tecla...", "Esperando tecla...", "Aguardando...",
            "Ожидание...", "In attesa...", "Oczekiwanie...", "Tuş bekleniyor...", "جارٍ الانتظار..."
        }
    },
    {
        "cmm_color_r",
        {
            "  Red (R)", "  红 (R)", "  紅 (R)", "  빨강 (R)", "  赤 (R)",
            "  Rot (R)", "  Rouge (R)", "  Rojo (R)", "  Rojo (R)", "  Vermelho (R)",
            "  Красный (R)", "  Rosso (R)", "  Czerwony (R)", "  Kırmızı (R)", "  أحمر (R)"
        }
    },
    {
        "cmm_color_g",
        {
            "  Green (G)", "  绿 (G)", "  綠 (G)", "  초록 (G)", "  緑 (G)",
            "  Grün (G)", "  Vert (G)", "  Verde (G)", "  Verde (G)", "  Verde (G)",
            "  Зелёный (G)", "  Verde (G)", "  Zielony (G)", "  Yeşil (G)", "  أخضر (G)"
        }
    },
    {
        "cmm_color_b",
        {
            "  Blue (B)", "  蓝 (B)", "  藍 (B)", "  파랑 (B)", "  青 (B)",
            "  Blau (B)", "  Bleu (B)", "  Azul (B)", "  Azul (B)", "  Azul (B)",
            "  Синий (B)", "  Blu (B)", "  Niebieski (B)", "  Mavi (B)", "  أزرق (B)"
        }
    },
    {
        "cmm_color_a",
        {
            "  Alpha (A)", "  透明度 (A)", "  透明度 (A)", "  투명도 (A)", "  不透明度 (A)",
            "  Deckkraft (A)", "  Opacité (A)", "  Opacidad (A)", "  Opacidad (A)", "  Opacidade (A)",
            "  Прозрачность (A)", "  Opacità (A)", "  Przezroczystość (A)", "  Opaklık (A)", "  الشفافية (A)"
        }
    },
    {
        "cmm_color_hex",
        {
            "  Hex (#RRGGBBAA)", "  十六进制 (Hex)", "  十六進位 (Hex)", "  16진수 (Hex)", "  16進数 (Hex)",
            "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)",
            "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)", "  Hex (#RRGGBBAA)"
        }
    },
    {
        "cmm_status_saved",
        {
            "Settings saved.", "设置已保存。", "設定已儲存。", "설정이 저장되었습니다.", "設定を保存しました。",
            "Einstellungen gespeichert.", "Paramètres enregistrés.", "Ajustes guardados.", "Ajustes guardados.", "Configurações salvas.",
            "Настройки сохранены.", "Impostazioni salvate.", "Ustawienia zapisane.", "Ayarlar kaydedildi.", "تم حفظ الإعدادات."
        }
    },
    {
        "cmm_restart_title",
        {
            "Restart Required", "需要重启", "需要重新啟動", "재시작 필요", "再起動が必要です",
            "Neustart erforderlich", "Redémarrage nécessaire", "Reinicio necesario", "Reinicio necesario", "Reinicialização necessária",
            "Требуется перезапуск", "Riavvio necessario", "Wymagane ponowne uruchomienie", "Yeniden başlatma gerekli", "إعادة التشغيل مطلوبة"
        }
    },
    {
        "cmm_restart_saved",
        {
            "Settings saved. Some changes will take effect after restarting the game.",
            "设置已保存。部分更改将在重启游戏后生效。",
            "設定已儲存。部分變更將在重新啟動遊戲後生效。",
            "설정이 저장되었습니다. 일부 변경 사항은 게임을 재시작한 후 적용됩니다.",
            "設定を保存しました。一部の変更はゲームの再起動後に反映されます。",
            "Einstellungen gespeichert. Einige Änderungen werden nach einem Neustart des Spiels wirksam.",
            "Paramètres enregistrés. Certains changements prendront effet après le redémarrage du jeu.",
            "Ajustes guardados. Algunos cambios se aplicarán después de reiniciar el juego.",
            "Ajustes guardados. Algunos cambios se aplicarán después de reiniciar el juego.",
            "Configurações salvas. Algumas alterações entrarão em vigor após reiniciar o jogo.",
            "Настройки сохранены. Некоторые изменения вступят в силу после перезапуска игры.",
            "Impostazioni salvate. Alcune modifiche avranno effetto dopo il riavvio del gioco.",
            "Ustawienia zapisane. Niektóre zmiany zaczną obowiązywać po ponownym uruchomieniu gry.",
            "Ayarlar kaydedildi. Bazı değişiklikler oyun yeniden başlatıldıktan sonra geçerli olacak.",
            "تم حفظ الإعدادات. ستسري بعض التغييرات بعد إعادة تشغيل اللعبة."
        }
    },
    {
        "cmm_status_reset",
        {
            "Default settings restored.", "已恢复当前分页默认设置。", "已恢復目前分頁預設值。", "현재 탭의 기본 설정이 복원되었습니다.", "現在のタブを初期設定に戻しました。",
            "Standardwerte wiederhergestellt.", "Paramètres par défaut restaurés.", "Valores predeterminados restaurados.", "Valores predeterminados restaurados.", "Padrões restaurados.",
            "Настройки по умолчанию восстановлены.", "Impostazioni predefinite ripristinate.", "Przywrócono ustawienia domyślne.", "Varsayılan ayarlar geri yüklendi.", "تمت استعادة الإعدادات الافتراضية."
        }
    },
    {
        "cmm_prompt_unsaved_title",
        {
            "Unsaved Changes", "未保存的更改", "未儲存的變更", "저장되지 않은 변경 사항", "未保存の変更",
            "Ungespeicherte Änderungen", "Modifications non enregistrées", "Cambios sin guardar", "Cambios sin guardar", "Alterações não salvas",
            "Несохранённые изменения", "Modifiche non salvate", "Niezapisane zmiany", "Kaydedilmemiş Değişiklikler", "تغييرات غير محفوظة"
        }
    },
    {
        "cmm_prompt_unsaved_body",
        {
            "You have unsaved changes. Do you want to save them before leaving?",
            "当前存在尚未保存的配置修改，是否在离开前保存？",
            "目前有尚未儲存的設定變更，是否在離開前儲存？",
            "저장되지 않은 설정 변경 사항이 있습니다. 나가기 전에 저장하시겠습니까?",
            "保存されていない設定変更があります。閉じる前に保存しますか？",
            "Es gibt ungespeicherte Änderungen. Möchten Sie sie vor dem Verlassen speichern?",
            "Vous avez des modifications non enregistrées. Voulez-vous les enregistrer avant de quitter ?",
            "Tienes cambios sin guardar. ¿Quieres guardarlos antes de salir?",
            "Tienes cambios sin guardar. ¿Quieres guardarlos antes de salir?",
            "Há alterações não salvas. Deseja salvar antes de sair?",
            "Есть несохранённые изменения. Сохранить перед выходом?",
            "Hai modifiche non salvate. Vuoi salvarle prima di uscire?",
            "Masz niezapisane zmiany. Czy chcesz je zapisać przed wyjściem?",
            "Kaydedilmemiş değişiklikler var. Çıkmadan önce kaydetmek ister misiniz?",
            "لديك تغييرات غير محفوظة. هل تريد حفظها قبل المغادرة؟"
        }
    },
    {
        "cmm_prompt_discard",
        {
            "Discard", "不保存", "不儲存", "저장 안 함", "保存しない",
            "Verwerfen", "Ignorer", "Descartar", "Descartar", "Descartar",
            "Не сохранять", "Scarta", "Odrzuć", "Kaydetme", "تجاهل"
        }
    },
    {
        "cmm_prompt_cancel",
        {
            "Cancel", "取消", "取消", "취소", "キャンセル",
            "Abbrechen", "Annuler", "Cancelar", "Cancelar", "Cancelar",
            "Отмена", "Annulla", "Anuluj", "İptal", "إلغاء"
        }
    },
    {
        "cmm_key_search",
        {
            "Search", "搜索", "搜尋", "검색", "検索",
            "Suchen", "Rechercher", "Buscar", "Buscar", "Pesquisar",
            "Поиск", "Cerca", "Szukaj", "Ara", "بحث"
        }
    },
    {
        "cmm_key_adjust",
        {
            "Adjust", "调整", "調整", "조절", "調整",
            "Anpassen", "Ajuster", "Ajustar", "Ajustar", "Ajustar",
            "Настроить", "Regola", "Dostosuj", "Ayarla", "تعديل"
        }
    },
    {
        "cmm_key_edit",
        {
            "Edit", "编辑", "編輯", "편집", "編集",
            "Bearbeiten", "Modifier", "Editar", "Editar", "Editar",
            "Изменить", "Modifica", "Edytuj", "Düzenle", "تعديل"
        }
    },
    {
        "cmm_key_open_homepage",
        {
            "Mod Page", "模组主页", "模組首頁", "모드 페이지", "MODページ",
            "Mod-Seite", "Page du mod", "Página del mod", "Página del mod", "Página do mod",
            "Страница мода", "Pagina della mod", "Strona moda", "Mod Sayfası", "صفحة التعديل"
        }
    },
    {
        "cmm_key_browse",
        {
            "Browse", "浏览", "瀏覽", "찾아보기", "参照",
            "Durchsuchen", "Parcourir", "Examinar", "Examinar", "Procurar",
            "Обзор", "Sfoglia", "Przeglądaj", "Gözat", "استعراض"
        }
    },
    {
        "cmm_key_expand",
        {
            "Expand", "展开", "展開", "펼치기", "展開",
            "Erweitern", "Déplier", "Expandir", "Expandir", "Expandir",
            "Развернуть", "Espandi", "Rozwiń", "Genişlet", "توسيع"
        }
    },
    {
        "cmm_key_record",
        {
            "Record", "录制", "錄製", "기록", "記録",
            "Aufnehmen", "Enregistrer", "Grabar", "Grabar", "Gravar",
            "Запись", "Registra", "Nagraj", "Kaydet", "تسجيل"
        }
    },
    {
        "cmm_key_switch",
        {
            "Switch", "切换", "切換", "전환", "切替",
            "Wechseln", "Changer", "Cambiar", "Cambiar", "Alternar",
            "Переключить", "Cambia", "Przełącz", "Değiştir", "تبديل"
        }
    },
    {
        "cmm_key_switch_thumb",
        {
            "Min & Max", "最小 & 最大", "最小 & 最大", "최소 & 최대", "最小 & 最大",
            "Min & Max", "Min & Max", "Mín & Máx", "Mín & Máx", "Mín & Máx",
            "Мин & Макс", "Min & Max", "Min & Maks", "Min & Maks", "الأدنى & الأقصى"
        }
    },
    {
        "cmm_key_parent",
        {
            "Parent", "上级目录", "上層目錄", "상위 폴더", "上の階層",
            "Übergeordnet", "Parent", "Subir", "Subir", "Acima",
            "Вверх", "Superiore", "W górę", "Üst Klasör", "الأعلى"
        }
    },
    {
        "cmm_search_placeholder",
        {
            "Search...", "输入关键词搜索...", "輸入關鍵詞搜尋...", "검색어 입력...", "検索...",
            "Suchen...", "Rechercher...", "Buscar...", "Buscar...", "Pesquisar...",
            "Поиск...", "Cerca...", "Szukaj...", "Ara...", "بحث..."
        }
    },
    {
        "cmm_file_folder",
        {
            "Folder", "文件夹", "資料夾", "폴더", "フォルダ",
            "Ordner", "Dossier", "Carpeta", "Carpeta", "Pasta",
            "Папка", "Cartella", "Folder", "Klasör", "مجلد"
        }
    },
    {
        "cmm_file_name",
        {
            "File Name", "文件名", "檔案名稱", "파일 이름", "ファイル名",
            "Dateiname", "Nom du fichier", "Nombre", "Nombre", "Nome do arquivo",
            "Имя файла", "Nome file", "Nazwa pliku", "Dosya Adı", "اسم الملف"
        }
    },
    {
        "cmm_file_drives",
        { "Drives", "盘符", "磁碟機", "드라이브", "ドライブ", "Laufwerke", "Lecteurs", "Unidades", "Unidades", "Unidades", "Диски", "Unità", "Dyski", "Sürücüler", "محركات الأقراص" }
    },
    {
        "cmm_file_path",
        { "Path", "路径", "路徑", "경로", "パス", "Pfad", "Chemin", "Ruta", "Ruta", "Caminho", "Путь", "Percorso", "Ścieżka", "Yol", "المسار" }
    },
    {
        "cmm_file_filter",
        { "File types", "文件类型", "檔案類型", "파일 형식", "ファイル形式", "Dateitypen", "Types de fichiers", "Tipos de archivo", "Tipos de archivo", "Tipos de arquivo", "Типы файлов", "Tipi di file", "Typy plików", "Dosya türleri", "أنواع الملفات" }
    },
    {
        "cmm_file_enter_name",
        { "Enter a file name.", "请输入文件名。", "請輸入檔案名稱。", "파일 이름을 입력하세요.", "ファイル名を入力してください。", "Dateinamen eingeben.", "Saisissez un nom de fichier.", "Introduce un nombre de archivo.", "Introduce un nombre de archivo.", "Insira um nome de arquivo.", "Введите имя файла.", "Inserisci un nome file.", "Wpisz nazwę pliku.", "Dosya adı girin.", "أدخل اسم الملف." }
    },
    {
        "cmm_file_invalid_name",
        { "Enter a valid file name.", "请输入有效的文件名。", "請輸入有效的檔案名稱。", "유효한 파일 이름을 입력하세요.", "有効なファイル名を入力してください。", "Gültigen Dateinamen eingeben.", "Saisissez un nom de fichier valide.", "Introduce un nombre válido.", "Introduce un nombre válido.", "Insira um nome de arquivo válido.", "Введите допустимое имя файла.", "Inserisci un nome valido.", "Wpisz prawidłową nazwę pliku.", "Geçerli bir dosya adı girin.", "أدخل اسم ملف صالحًا." }
    },
    {
        "cmm_file_unavailable",
        { "The file or folder is unavailable.", "无法访问此文件或文件夹。", "無法存取此檔案或資料夾。", "파일 또는 폴더에 접근할 수 없습니다.", "ファイルまたはフォルダーにアクセスできません。", "Datei oder Ordner nicht verfügbar.", "Fichier ou dossier inaccessible.", "El archivo o carpeta no está disponible.", "El archivo o carpeta no está disponible.", "Arquivo ou pasta indisponível.", "Файл или папка недоступны.", "File o cartella non disponibile.", "Plik lub folder jest niedostępny.", "Dosya veya klasöre erişilemiyor.", "الملف أو المجلد غير متاح." }
    },
    {
        "cmm_file_overwrite_title",
        {
            "Overwrite File", "覆盖文件", "覆寫檔案", "파일 덮어쓰기", "ファイルの上書き",
            "Datei überschreiben", "Écraser le fichier", "Sobrescribir", "Sobrescribir", "Sobrescrever",
            "Перезаписать файл", "Sovrascrivi file", "Nadpisz plik", "Dosyanın Üzerine Yaz", "استبدال الملف"
        }
    },
    {
        "cmm_file_overwrite_msg",
        {
            "The target file already exists. Overwrite it?",
            "目标文件已存在，是否覆盖？",
            "目標檔案已存在，是否覆寫？",
            "대상 파일이 이미 있습니다. 덮어쓰시겠습니까?",
            "同名のファイルが既に存在します。上書きしますか？",
            "Die Zieldatei existiert bereits. Überschreiben?",
            "Le fichier cible existe déjà. L'écraser ?",
            "El archivo de destino ya existe. ¿Sobrescribir?",
            "El archivo de destino ya existe. ¿Sobrescribir?",
            "O arquivo de destino já existe. Sobrescrever?",
            "Целевой файл уже существует. Перезаписать?",
            "Il file di destinazione esiste già. Sovrascriverlo?",
            "Plik docelowy już istnieje. Nadpisać?",
            "Hedef dosya zaten var. Üzerine yazılsın mı?",
            "الملف الهدف موجود بالفعل. هل تريد استبداله؟"
        }
    },
    {
        "cmm_file_overwrite_yes",
        {
            "Overwrite", "覆盖", "覆寫", "덮어쓰기", "上書き",
            "Überschreiben", "Écraser", "Sobrescribir", "Sobrescribir", "Sobrescrever",
            "Перезаписать", "Sovrascrivi", "Nadpisz", "Üzerine Yaz", "استبدال"
        }
    },
    // 宿主诊断页：模组健康状态、回调计数与重新启用说明
    // Host diagnostics page: mod health, callback counters and re-enable explanations
    { "cmm_diag_tab", { "Diagnostics", "诊断", "診斷", "진단", "診断", "Diagnose", "Diagnostic", "Diagnóstico", "Diagnóstico", "Diagnóstico", "Диагностика", "Diagnostica", "Diagnostyka", "Tanılama", "التشخيص" } },
    { "cmm_diag_overview", { "Overview", "概览", "概覽", "개요", "概要", "Übersicht", "Vue d’ensemble", "Resumen", "Resumen", "Visão geral", "Обзор", "Panoramica", "Przegląd", "Genel Bakış", "نظرة عامة" } },
    {
        "cmm_diag_intro",
        {
            "Health of every registered mod during this game session. A mod whose callback runs longer than the callback timeout is no longer called; exceptions raised inside callbacks are caught and counted.",
            "本次游戏会话中所有已注册模组的运行状况。回调执行时间超过回调超时的模组将不再被调用；回调内发生的异常会被拦截并计数。",
            "本次遊戲工作階段中所有已註冊模組的執行狀況。回呼執行時間超過回呼逾時的模組將不再被呼叫；回呼內發生的例外會被攔截並計數。",
            "이번 게임 세션에서 등록된 모든 모드의 상태입니다. 콜백 실행 시간이 콜백 시간 제한을 넘은 모드는 더 이상 호출되지 않으며, 콜백 내부의 예외는 차단되어 집계됩니다.",
            "このゲームセッション中に登録されたすべてのMODの状態です。コールバックがタイムアウトを超えたMODは以後呼び出されません。コールバック内の例外は捕捉され、集計されます。",
            "Zustand aller registrierten Mods in dieser Spielsitzung. Ein Mod, dessen Callback länger als das Callback-Zeitlimit läuft, wird nicht mehr aufgerufen; Ausnahmen in Callbacks werden abgefangen und gezählt.",
            "État de chaque mod enregistré pendant cette session de jeu. Un mod dont un callback dépasse le délai d’expiration n’est plus appelé ; les exceptions levées dans les callbacks sont interceptées et comptées.",
            "Estado de cada mod registrado durante esta sesión de juego. Un mod cuyo callback supera el tiempo límite deja de llamarse; las excepciones dentro de los callbacks se capturan y se cuentan.",
            "Estado de cada mod registrado durante esta sesión de juego. Un mod cuyo callback supera el tiempo límite deja de llamarse; las excepciones dentro de los callbacks se capturan y se cuentan.",
            "Estado de cada mod registrado nesta sessão de jogo. Um mod cujo callback excede o tempo limite deixa de ser chamado; exceções dentro dos callbacks são capturadas e contadas.",
            "Состояние всех зарегистрированных модов в текущей игровой сессии. Мод, чей обратный вызов выполняется дольше тайм-аута, больше не вызывается; исключения внутри обратных вызовов перехватываются и подсчитываются.",
            "Stato di ogni mod registrata in questa sessione di gioco. Una mod il cui callback supera il timeout non viene più chiamata; le eccezioni nei callback vengono intercettate e contate.",
            "Stan wszystkich zarejestrowanych modów w tej sesji gry. Mod, którego wywołanie zwrotne trwa dłużej niż limit czasu, nie jest już wywoływany; wyjątki w wywołaniach zwrotnych są przechwytywane i zliczane.",
            "Bu oyun oturumunda kayıtlı tüm modların durumu. Geri çağrısı zaman aşımını aşan bir mod artık çağrılmaz; geri çağrılardaki istisnalar yakalanır ve sayılır.",
            "حالة كل تعديل مسجّل خلال جلسة اللعب هذه. التعديل الذي يتجاوز استدعاؤه المهلة لا يُستدعى بعد ذلك، ويتم اعتراض الاستثناءات داخل الاستدعاءات وعدّها."
        }
    },
    { "cmm_diag_timeout", { "Callback timeout", "回调超时", "回呼逾時", "콜백 시간 제한", "コールバックのタイムアウト", "Callback-Zeitlimit", "Délai des callbacks", "Tiempo límite de callbacks", "Tiempo límite de callbacks", "Tempo limite de callbacks", "Тайм-аут обратных вызовов", "Timeout dei callback", "Limit czasu wywołań", "Geri çağrı zaman aşımı", "مهلة الاستدعاء" } },
    { "cmm_diag_off", { "Off", "关闭", "關閉", "끔", "オフ", "Aus", "Désactivé", "Desactivado", "Desactivado", "Desligado", "Выкл.", "Disattivato", "Wyłączony", "Kapalı", "متوقف" } },
    { "cmm_diag_mods", { "Mods", "模组", "模組", "모드", "MOD", "Mods", "Mods", "Mods", "Mods", "Mods", "Моды", "Mod", "Mody", "Modlar", "التعديلات" } },
    { "cmm_diag_copy_title", { "Copy Report", "复制报告", "複製報告", "보고서 복사", "レポートをコピー", "Bericht kopieren", "Copier le rapport", "Copiar informe", "Copiar informe", "Copiar relatório", "Копировать отчёт", "Copia rapporto", "Kopiuj raport", "Raporu Kopyala", "نسخ التقرير" } },
    { "cmm_diag_copy_btn", { "Copy", "复制", "複製", "복사", "コピー", "Kopieren", "Copier", "Copiar", "Copiar", "Copiar", "Копировать", "Copia", "Kopiuj", "Kopyala", "نسخ" } },
    {
        "cmm_diag_copy_desc",
        {
            "Copies a plain-text report of this page to the clipboard, ready to paste into a bug report.",
            "将本页内容以纯文本报告复制到剪贴板，可直接粘贴到问题反馈中。",
            "將本頁內容以純文字報告複製到剪貼簿，可直接貼到問題回報中。",
            "이 페이지의 내용을 일반 텍스트 보고서로 클립보드에 복사합니다. 버그 보고에 바로 붙여 넣을 수 있습니다.",
            "このページの内容をプレーンテキストのレポートとしてクリップボードにコピーします。不具合報告にそのまま貼り付けられます。",
            "Kopiert einen Textbericht dieser Seite in die Zwischenablage, bereit zum Einfügen in einen Fehlerbericht.",
            "Copie un rapport texte de cette page dans le presse-papiers, prêt à coller dans un rapport de bug.",
            "Copia un informe de texto de esta página al portapapeles, listo para pegarlo en un informe de errores.",
            "Copia un informe de texto de esta página al portapapeles, listo para pegarlo en un reporte de errores.",
            "Copia um relatório em texto desta página para a área de transferência, pronto para colar em um relato de bug.",
            "Копирует текстовый отчёт этой страницы в буфер обмена, чтобы вставить его в сообщение об ошибке.",
            "Copia negli appunti un rapporto testuale di questa pagina, pronto da incollare in una segnalazione di bug.",
            "Kopiuje tekstowy raport tej strony do schowka, gotowy do wklejenia w zgłoszeniu błędu.",
            "Bu sayfanın düz metin raporunu panoya kopyalar; hata bildirimine doğrudan yapıştırılabilir.",
            "ينسخ تقريرًا نصيًا لهذه الصفحة إلى الحافظة، جاهزًا للصقه في بلاغ عن خطأ."
        }
    },
    {
        "cmm_diag_copy_ok",
        {
            "Report copied to the clipboard.",
            "报告已复制到剪贴板。",
            "報告已複製到剪貼簿。",
            "보고서를 클립보드에 복사했습니다.",
            "レポートをクリップボードにコピーしました。",
            "Bericht in die Zwischenablage kopiert.",
            "Rapport copié dans le presse-papiers.",
            "Informe copiado al portapapeles.",
            "Informe copiado al portapapeles.",
            "Relatório copiado para a área de transferência.",
            "Отчёт скопирован в буфер обмена.",
            "Rapporto copiato negli appunti.",
            "Raport skopiowano do schowka.",
            "Rapor panoya kopyalandı.",
            "تم نسخ التقرير إلى الحافظة."
        }
    },
    {
        "cmm_diag_copy_fail",
        {
            "The clipboard could not be opened. Please try again.",
            "无法打开剪贴板，请重试。",
            "無法開啟剪貼簿，請重試。",
            "클립보드를 열 수 없습니다. 다시 시도해 주세요.",
            "クリップボードを開けませんでした。もう一度お試しください。",
            "Die Zwischenablage konnte nicht geöffnet werden. Bitte erneut versuchen.",
            "Impossible d’ouvrir le presse-papiers. Veuillez réessayer.",
            "No se pudo abrir el portapapeles. Inténtalo de nuevo.",
            "No se pudo abrir el portapapeles. Inténtalo de nuevo.",
            "Não foi possível abrir a área de transferência. Tente novamente.",
            "Не удалось открыть буфер обмена. Повторите попытку.",
            "Impossibile aprire gli appunti. Riprova.",
            "Nie można otworzyć schowka. Spróbuj ponownie.",
            "Pano açılamadı. Lütfen tekrar deneyin.",
            "تعذّر فتح الحافظة. يُرجى المحاولة مرة أخرى."
        }
    },
    { "cmm_diag_refresh_title", { "Refresh", "刷新", "重新整理", "새로 고침", "更新", "Aktualisieren", "Actualiser", "Actualizar", "Actualizar", "Atualizar", "Обновить", "Aggiorna", "Odśwież", "Yenile", "تحديث" } },
    {
        "cmm_diag_refresh_desc",
        {
            "Reloads the counters. Timeouts and exceptions update this page by themselves within a few seconds.",
            "重新读取计数。发生超时或异常时，本页会在几秒内自动更新。",
            "重新讀取計數。發生逾時或例外時，本頁會在幾秒內自動更新。",
            "카운터를 다시 불러옵니다. 시간 초과나 예외가 발생하면 몇 초 안에 이 페이지가 자동으로 갱신됩니다.",
            "カウンターを再読み込みします。タイムアウトや例外が発生すると、このページは数秒以内に自動で更新されます。",
            "Lädt die Zähler neu. Bei Zeitüberschreitungen und Ausnahmen aktualisiert sich diese Seite innerhalb weniger Sekunden von selbst.",
            "Recharge les compteurs. Les dépassements de délai et les exceptions mettent cette page à jour d’eux-mêmes en quelques secondes.",
            "Vuelve a cargar los contadores. Los tiempos agotados y las excepciones actualizan esta página por sí solos en unos segundos.",
            "Vuelve a cargar los contadores. Los tiempos agotados y las excepciones actualizan esta página por sí solos en unos segundos.",
            "Recarrega os contadores. Tempos esgotados e exceções atualizam esta página sozinhos em poucos segundos.",
            "Перезагружает счётчики. При тайм-аутах и исключениях страница сама обновляется в течение нескольких секунд.",
            "Ricarica i contatori. Timeout ed eccezioni aggiornano questa pagina da soli entro pochi secondi.",
            "Ponownie wczytuje liczniki. Przekroczenia czasu i wyjątki same odświeżają tę stronę w ciągu kilku sekund.",
            "Sayaçları yeniden yükler. Zaman aşımları ve istisnalar bu sayfayı birkaç saniye içinde kendiliğinden günceller.",
            "يعيد تحميل العدّادات. تُحدّث حالات انتهاء المهلة والاستثناءات هذه الصفحة تلقائيًا خلال ثوانٍ."
        }
    },
    { "cmm_diag_status", { "Status", "状态", "狀態", "상태", "状態", "Status", "État", "Estado", "Estado", "Status", "Состояние", "Stato", "Stan", "Durum", "الحالة" } },
    { "cmm_diag_state_ok", { "OK", "正常", "正常", "정상", "正常", "OK", "OK", "Correcto", "Correcto", "OK", "Норма", "OK", "OK", "Normal", "سليم" } },
    { "cmm_diag_state_faulted", { "Exceptions caught", "已拦截异常", "已攔截例外", "예외 차단됨", "例外を捕捉", "Ausnahmen abgefangen", "Exceptions interceptées", "Excepciones capturadas", "Excepciones capturadas", "Exceções capturadas", "Перехвачены исключения", "Eccezioni intercettate", "Przechwycono wyjątki", "İstisnalar yakalandı", "تم اعتراض استثناءات" } },
    { "cmm_diag_state_disabled", { "Disabled after timeout", "超时后已停用", "逾時後已停用", "시간 초과로 비활성화됨", "タイムアウトにより停止", "Nach Zeitüberschreitung deaktiviert", "Désactivé après dépassement du délai", "Desactivado por tiempo agotado", "Desactivado por tiempo agotado", "Desativado por tempo esgotado", "Отключён после тайм-аута", "Disattivata dopo il timeout", "Wyłączony po przekroczeniu czasu", "Zaman aşımı sonrası devre dışı", "معطّل بعد انتهاء المهلة" } },
    { "cmm_diag_state_running", { "Disabled, call still running", "已停用，调用仍在执行", "已停用，呼叫仍在執行", "비활성화됨, 호출 실행 중", "停止中（呼び出しが実行中）", "Deaktiviert, Aufruf läuft noch", "Désactivé, appel toujours en cours", "Desactivado, la llamada sigue en curso", "Desactivado, la llamada sigue en curso", "Desativado, chamada ainda em execução", "Отключён, вызов ещё выполняется", "Disattivata, chiamata ancora in corso", "Wyłączony, wywołanie wciąż trwa", "Devre dışı, çağrı hâlâ sürüyor", "معطّل، والاستدعاء ما زال قيد التنفيذ" } },
    { "cmm_diag_col_callback", { "Callback", "回调", "回呼", "콜백", "コールバック", "Callback", "Callback", "Callback", "Callback", "Callback", "Обратный вызов", "Callback", "Wywołanie", "Geri çağrı", "الاستدعاء" } },
    { "cmm_diag_col_calls", { "Calls", "调用次数", "呼叫次數", "호출 수", "呼び出し回数", "Aufrufe", "Appels", "Llamadas", "Llamadas", "Chamadas", "Вызовы", "Chiamate", "Wywołania", "Çağrı", "الاستدعاءات" } },
    { "cmm_diag_col_timeouts", { "Timeouts", "超时", "逾時", "시간 초과", "タイムアウト", "Zeitüberschreitungen", "Délais dépassés", "Tiempos agotados", "Tiempos agotados", "Tempos esgotados", "Тайм-ауты", "Timeout", "Przekroczenia", "Zaman aşımı", "انتهاء المهلة" } },
    { "cmm_diag_col_exceptions", { "Exceptions", "异常", "例外", "예외", "例外", "Ausnahmen", "Exceptions", "Excepciones", "Excepciones", "Exceções", "Исключения", "Eccezioni", "Wyjątki", "İstisna", "الاستثناءات" } },
    { "cmm_diag_col_avg", { "Average (ms)", "平均 (ms)", "平均 (ms)", "평균 (ms)", "平均 (ms)", "Mittel (ms)", "Moyenne (ms)", "Media (ms)", "Promedio (ms)", "Média (ms)", "Среднее (мс)", "Media (ms)", "Średnio (ms)", "Ortalama (ms)", "المتوسط (ms)" } },
    { "cmm_diag_col_slowest", { "Slowest (ms)", "最慢 (ms)", "最慢 (ms)", "최대 (ms)", "最長 (ms)", "Langsamster (ms)", "Plus lent (ms)", "Más lento (ms)", "Más lento (ms)", "Mais lento (ms)", "Максимум (мс)", "Più lento (ms)", "Najdłużej (ms)", "En yavaş (ms)", "الأبطأ (ms)" } },
    { "cmm_diag_version", { "Version", "版本", "版本", "버전", "バージョン", "Version", "Version", "Versión", "Versión", "Versão", "Версия", "Versione", "Wersja", "Sürüm", "الإصدار" } },
    { "cmm_diag_author", { "Author", "作者", "作者", "작성자", "作成者", "Autor", "Auteur", "Autor", "Autor", "Autor", "Автор", "Autore", "Autor", "Yazar", "المؤلف" } },
    { "cmm_diag_api", { "API", "API", "API", "API", "API", "API", "API", "API", "API", "API", "API", "API", "API", "API", "API" } },
    { "cmm_diag_module", { "Module", "模块", "模組檔案", "모듈", "モジュール", "Modul", "Module", "Módulo", "Módulo", "Módulo", "Модуль", "Modulo", "Moduł", "Modül", "الوحدة" } },
    { "cmm_diag_overlays", { "Overlay layers", "叠加层", "疊加層", "오버레이 레이어", "オーバーレイ", "Overlay-Ebenen", "Calques d’overlay", "Capas de superposición", "Capas de superposición", "Camadas de sobreposição", "Слои оверлея", "Livelli overlay", "Warstwy nakładki", "Katmanlar", "طبقات التراكب" } },
    { "cmm_diag_hotkeys", { "Hotkey listeners", "热键监听", "熱鍵監聽", "단축키 리스너", "ホットキー", "Hotkey-Listener", "Écouteurs de raccourcis", "Atajos registrados", "Atajos registrados", "Atalhos registrados", "Горячие клавиши", "Tasti rapidi", "Skróty klawiszowe", "Kısayol dinleyicileri", "مستمعو الاختصارات" } },
    { "cmm_diag_calls", { "Callback calls", "回调调用", "回呼呼叫", "콜백 호출", "コールバック呼び出し", "Callback-Aufrufe", "Appels de callbacks", "Llamadas a callbacks", "Llamadas a callbacks", "Chamadas de callbacks", "Вызовы обратных вызовов", "Chiamate ai callback", "Wywołania zwrotne", "Geri çağrı sayısı", "استدعاءات" } },
    { "cmm_diag_avg", { "Average", "平均", "平均", "평균", "平均", "Mittel", "Moyenne", "Media", "Promedio", "Média", "Среднее", "Media", "Średnio", "Ortalama", "المتوسط" } },
    { "cmm_diag_slowest", { "Slowest", "最慢", "最慢", "최대", "最長", "Langsamster", "Plus lent", "Más lento", "Más lento", "Mais lento", "Максимум", "Più lento", "Najdłużej", "En yavaş", "الأبطأ" } },
    { "cmm_diag_last_error", { "Last error", "最近错误", "最近錯誤", "최근 오류", "直近のエラー", "Letzter Fehler", "Dernière erreur", "Último error", "Último error", "Último erro", "Последняя ошибка", "Ultimo errore", "Ostatni błąd", "Son hata", "آخر خطأ" } },
    { "cmm_diag_none", { "None", "无", "無", "없음", "なし", "Keiner", "Aucune", "Ninguno", "Ninguno", "Nenhum", "Нет", "Nessuno", "Brak", "Yok", "لا يوجد" } },
    { "cmm_diag_err_timeout", { "Timed out", "超时", "逾時", "시간 초과", "タイムアウト", "Zeitüberschreitung", "Délai dépassé", "Tiempo agotado", "Tiempo agotado", "Tempo esgotado", "Тайм-аут", "Timeout", "Przekroczono czas", "Zaman aşımı", "انتهت المهلة" } },
    { "cmm_diag_err_exception", { "Exception", "异常", "例外", "예외", "例外", "Ausnahme", "Exception", "Excepción", "Excepción", "Exceção", "Исключение", "Eccezione", "Wyjątek", "İstisna", "استثناء" } },
    { "cmm_diag_running_for", { "Running for", "已执行", "已執行", "실행 시간", "実行時間", "Läuft seit", "En cours depuis", "En curso desde hace", "En curso desde hace", "Em execução há", "Выполняется", "In corso da", "Trwa od", "Süren", "قيد التنفيذ منذ" } },
    {
        "cmm_diag_never_called",
        {
            "No callbacks have been called yet.",
            "尚未调用过任何回调。",
            "尚未呼叫過任何回呼。",
            "아직 호출된 콜백이 없습니다.",
            "まだコールバックは呼び出されていません。",
            "Bisher wurde kein Callback aufgerufen.",
            "Aucun callback n’a encore été appelé.",
            "Todavía no se ha llamado a ningún callback.",
            "Todavía no se ha llamado a ningún callback.",
            "Nenhum callback foi chamado ainda.",
            "Обратные вызовы ещё не выполнялись.",
            "Nessun callback è stato ancora chiamato.",
            "Nie wywołano jeszcze żadnego wywołania zwrotnego.",
            "Henüz hiçbir geri çağrı yapılmadı.",
            "لم يتم استدعاء أي استدعاء بعد."
        }
    },
    { "cmm_diag_reenable_title", { "Re-enable Callbacks", "重新启用回调", "重新啟用回呼", "콜백 다시 활성화", "コールバックを再有効化", "Callbacks wieder aktivieren", "Réactiver les callbacks", "Reactivar callbacks", "Reactivar callbacks", "Reativar callbacks", "Включить обратные вызовы", "Riattiva i callback", "Włącz ponownie wywołania", "Geri çağrıları yeniden etkinleştir", "إعادة تفعيل الاستدعاءات" } },
    { "cmm_diag_reenable_btn", { "Re-enable", "重新启用", "重新啟用", "다시 활성화", "再有効化", "Aktivieren", "Réactiver", "Reactivar", "Reactivar", "Reativar", "Включить", "Riattiva", "Włącz", "Etkinleştir", "إعادة التفعيل" } },
    {
        "cmm_diag_reenable_desc",
        {
            "This mod was switched off after a callback exceeded the timeout. That call has returned, so the host can call the mod again. If the cause is still there, the menu or the game can freeze again until the call returns.",
            "该模组因回调超时而被停用。超时的调用已经返回，因此可以让宿主重新调用它。若问题仍然存在，菜单或游戏可能会再次卡住，直到该调用返回。",
            "該模組因回呼逾時而被停用。逾時的呼叫已經返回，因此可以讓宿主重新呼叫它。若問題仍然存在，選單或遊戲可能會再次卡住，直到該呼叫返回。",
            "콜백이 시간 제한을 넘어 이 모드가 비활성화되었습니다. 해당 호출은 이미 반환되었으므로 다시 호출할 수 있습니다. 원인이 남아 있으면 호출이 끝날 때까지 메뉴나 게임이 다시 멈출 수 있습니다.",
            "コールバックがタイムアウトを超えたため、このMODは停止されました。その呼び出しは既に戻ったため、再び呼び出せます。原因が残っている場合、呼び出しが戻るまでメニューやゲームが再び固まることがあります。",
            "Dieser Mod wurde abgeschaltet, nachdem ein Callback das Zeitlimit überschritten hat. Dieser Aufruf ist inzwischen zurückgekehrt, daher kann der Host den Mod wieder aufrufen. Besteht die Ursache weiter, können Menü oder Spiel erneut einfrieren, bis der Aufruf zurückkehrt.",
            "Ce mod a été désactivé après qu’un callback a dépassé le délai. Cet appel s’est terminé, l’hôte peut donc rappeler le mod. Si la cause persiste, le menu ou le jeu peut se figer à nouveau jusqu’au retour de l’appel.",
            "Este mod se desactivó porque un callback superó el tiempo límite. Esa llamada ya terminó, así que el host puede volver a llamarlo. Si la causa persiste, el menú o el juego pueden congelarse de nuevo hasta que la llamada termine.",
            "Este mod se desactivó porque un callback superó el tiempo límite. Esa llamada ya terminó, así que el host puede volver a llamarlo. Si la causa persiste, el menú o el juego pueden congelarse de nuevo hasta que la llamada termine.",
            "Este mod foi desativado porque um callback excedeu o tempo limite. Essa chamada já retornou, então o host pode chamá-lo novamente. Se a causa persistir, o menu ou o jogo podem travar de novo até a chamada retornar.",
            "Мод был отключён, потому что обратный вызов превысил тайм-аут. Этот вызов уже завершился, поэтому мод можно снова вызывать. Если причина не устранена, меню или игра могут снова зависнуть до завершения вызова.",
            "Questa mod è stata disattivata perché un callback ha superato il timeout. Quella chiamata è terminata, quindi l’host può richiamarla. Se la causa persiste, il menu o il gioco possono bloccarsi di nuovo finché la chiamata non termina.",
            "Ten mod został wyłączony, ponieważ wywołanie zwrotne przekroczyło limit czasu. To wywołanie już się zakończyło, więc host może ponownie go wywoływać. Jeśli przyczyna nadal istnieje, menu lub gra mogą znów się zawiesić do czasu zakończenia wywołania.",
            "Bir geri çağrı zaman aşımını aştığı için bu mod devre dışı bırakıldı. O çağrı geri döndü, bu nedenle mod yeniden çağrılabilir. Sorun sürüyorsa menü veya oyun, çağrı dönene kadar yeniden donabilir.",
            "تم تعطيل هذا التعديل لأن أحد استدعاءاته تجاوز المهلة. لقد انتهى ذلك الاستدعاء، لذا يمكن استدعاء التعديل مجددًا. إذا استمر السبب فقد تتجمد القائمة أو اللعبة مرة أخرى حتى ينتهي الاستدعاء."
        }
    },
    { "cmm_diag_confirm_title", { "Re-enable this mod?", "重新启用此模组？", "重新啟用此模組？", "이 모드를 다시 활성화할까요?", "このMODを再有効化しますか？", "Diesen Mod wieder aktivieren?", "Réactiver ce mod ?", "¿Reactivar este mod?", "¿Reactivar este mod?", "Reativar este mod?", "Включить этот мод снова?", "Riattivare questa mod?", "Włączyć ponownie ten mod?", "Bu mod yeniden etkinleştirilsin mi?", "إعادة تفعيل هذا التعديل؟" } },
    {
        "cmm_diag_confirm_body",
        {
            "The host will call this mod's callbacks again. If it hangs again, the menu or the game can freeze until the call returns, and the mod will be switched off again. Continue?",
            "宿主将重新调用此模组的回调。若它再次卡住，菜单或游戏可能会冻结直到该调用返回，随后模组会再次被停用。是否继续？",
            "宿主將重新呼叫此模組的回呼。若它再次卡住，選單或遊戲可能會凍結直到該呼叫返回，隨後模組會再次被停用。是否繼續？",
            "이 모드의 콜백을 다시 호출합니다. 다시 멈추면 호출이 끝날 때까지 메뉴나 게임이 정지할 수 있으며, 모드는 다시 비활성화됩니다. 계속할까요?",
            "このMODのコールバックを再び呼び出します。再び固まった場合、呼び出しが戻るまでメニューやゲームが停止し、MODは再び停止されます。続行しますか？",
            "Der Host ruft die Callbacks dieses Mods wieder auf. Hängt er erneut, können Menü oder Spiel einfrieren, bis der Aufruf zurückkehrt, und der Mod wird wieder abgeschaltet. Fortfahren?",
            "L’hôte appellera de nouveau les callbacks de ce mod. S’il bloque encore, le menu ou le jeu peut se figer jusqu’au retour de l’appel, puis le mod sera de nouveau désactivé. Continuer ?",
            "El host volverá a llamar a los callbacks de este mod. Si vuelve a bloquearse, el menú o el juego pueden congelarse hasta que la llamada termine y el mod se desactivará otra vez. ¿Continuar?",
            "El host volverá a llamar a los callbacks de este mod. Si vuelve a bloquearse, el menú o el juego pueden congelarse hasta que la llamada termine y el mod se desactivará otra vez. ¿Continuar?",
            "O host chamará novamente os callbacks deste mod. Se travar outra vez, o menu ou o jogo podem congelar até a chamada retornar, e o mod será desativado de novo. Continuar?",
            "Хост снова будет вызывать обратные вызовы этого мода. Если он опять зависнет, меню или игра могут застыть до завершения вызова, а мод снова будет отключён. Продолжить?",
            "L’host richiamerà i callback di questa mod. Se si blocca di nuovo, il menu o il gioco possono bloccarsi finché la chiamata non termina e la mod verrà disattivata di nuovo. Continuare?",
            "Host ponownie będzie wywoływać funkcje zwrotne tego moda. Jeśli znów się zawiesi, menu lub gra mogą zamarznąć do zakończenia wywołania, a mod zostanie ponownie wyłączony. Kontynuować?",
            "Ana program bu modun geri çağrılarını yeniden çağıracak. Yine takılırsa menü veya oyun çağrı dönene kadar donabilir ve mod yeniden devre dışı bırakılır. Devam edilsin mi?",
            "سيستدعي المضيف استدعاءات هذا التعديل مرة أخرى. إذا تعلّق مجددًا فقد تتجمد القائمة أو اللعبة حتى ينتهي الاستدعاء، وسيُعطَّل التعديل مرة أخرى. هل تريد المتابعة؟"
        }
    },
    {
        "cmm_diag_wait",
        {
            "A call into this mod is still running. Re-enabling becomes available only after it returns; this page updates by itself.",
            "此模组的一个调用仍在执行。只有在它返回后才能重新启用；本页会自动更新。",
            "此模組的一個呼叫仍在執行。只有在它返回後才能重新啟用；本頁會自動更新。",
            "이 모드에 대한 호출이 아직 실행 중입니다. 호출이 반환된 후에만 다시 활성화할 수 있으며, 이 페이지는 자동으로 갱신됩니다.",
            "このMODへの呼び出しはまだ実行中です。戻った後にのみ再有効化できます。このページは自動で更新されます。",
            "Ein Aufruf in diesen Mod läuft noch. Erst wenn er zurückkehrt, lässt sich der Mod wieder aktivieren; diese Seite aktualisiert sich von selbst.",
            "Un appel vers ce mod est toujours en cours. La réactivation ne sera possible qu’après son retour ; cette page se met à jour d’elle-même.",
            "Una llamada a este mod sigue en curso. Solo se podrá reactivar cuando termine; esta página se actualiza sola.",
            "Una llamada a este mod sigue en curso. Solo se podrá reactivar cuando termine; esta página se actualiza sola.",
            "Uma chamada a este mod ainda está em execução. Só será possível reativá-lo depois que ela retornar; esta página se atualiza sozinha.",
            "Вызов этого мода ещё выполняется. Включить мод можно будет только после его завершения; страница обновится сама.",
            "Una chiamata a questa mod è ancora in corso. Sarà possibile riattivarla solo dopo che termina; questa pagina si aggiorna da sola.",
            "Wywołanie tego moda wciąż trwa. Ponowne włączenie będzie możliwe dopiero po jego zakończeniu; strona odświeży się sama.",
            "Bu moda yapılan bir çağrı hâlâ sürüyor. Yeniden etkinleştirme yalnızca çağrı döndükten sonra mümkün olur; bu sayfa kendiliğinden güncellenir.",
            "ما زال أحد استدعاءات هذا التعديل قيد التنفيذ. لن تتوفر إعادة التفعيل إلا بعد انتهائه، وستُحدَّث هذه الصفحة تلقائيًا."
        }
    }
};

} // namespace 匿名命名空间结束
// anonymous namespace end

// 返回全部可选语言的描述表
// Return the table of all selectable language descriptors
const std::array<LanguageDescriptor, 16>& I18nManager::GetSupportedLanguages() {
    return kSupportedLanguages;
}

// 把语言代码/别名/母语名映射为 kSupportedLanguages 的下标（无法识别时返回 0 = Auto）
// Map a language code/alias/native name to an index into kSupportedLanguages (unrecognized -> 0 = Auto)
int I18nManager::FindLanguageOptionIndex(std::string_view codeOrName) {
    const std::string norm = NormalizeLang(codeOrName);
    // 依次匹配各种别名：auto、ISO 639-1/2、BCP-35、游戏内代码、Steam 语言名与英文全称等
    // Match aliases in turn: auto, ISO 639-1/2, BCP-35, in-game codes, Steam language names, and English full names
    if (norm.empty() || norm == "auto" || norm == "automatic" || norm == "default" || norm == "system") return 0;
    if (norm == "zh" || norm == "zh-cn" || norm == "zh-hans" || norm == "zh-sg" || norm == "zho-cn" || norm == "chs" || norm == "cn" || norm == "schinese" || norm == "simplifiedchinese") return 1;
    if (norm == "zh-tw" || norm == "zh-hk" || norm == "zh-mo" || norm == "zh-hant" || norm == "zho-tw" || norm == "cht" || norm == "tw" || norm == "tchinese" || norm == "traditionalchinese") return 2;
    if (norm == "en" || norm == "en-us" || norm == "en-gb" || norm == "eng" || norm == "english") return 3;
    if (norm == "ko" || norm == "ko-kr" || norm == "kr" || norm == "kor" || norm == "korean" || norm == "koreana") return 4;
    if (norm == "ja" || norm == "ja-jp" || norm == "jp" || norm == "jpn" || norm == "japanese") return 5;
    if (norm == "de" || norm == "de-de" || norm == "ger" || norm == "deu" || norm == "german") return 6;
    if (norm == "fr" || norm == "fr-fr" || norm == "fre" || norm == "fra" || norm == "french") return 7;
    if (norm == "es" || norm == "es-es" || norm == "spa-es" || norm == "spanish") return 8;
    if (norm == "es-mx" || norm == "es-419" || norm == "spa-mx" || norm == "latam") return 9;
    if (norm == "pt" || norm == "pt-br" || norm == "pt-pt" || norm == "por-br" || norm == "brazilian" || norm == "brazilianportuguese" || norm == "portuguese") return 10;
    if (norm == "ru" || norm == "ru-ru" || norm == "rus" || norm == "russian") return 11;
    if (norm == "it" || norm == "it-it" || norm == "ita" || norm == "italian") return 12;
    if (norm == "pl" || norm == "pl-pl" || norm == "pol" || norm == "polish") return 13;
    if (norm == "tr" || norm == "tr-tr" || norm == "tur" || norm == "turkish") return 14;
    if (norm == "ar" || norm == "ar-sa" || norm == "ara" || norm == "arabic") return 15;

    // 也允许直接传入 "Auto" 的某个本地化显示名
    // Also accept a localized display name of "Auto" itself
    for (const auto& row : kBuiltinRows) {
        if (std::strcmp(row.key, "cmm_lang_auto") == 0) {
            for (const char* t : row.texts) {
                if (t && codeOrName == t) return 0;
            }
            break;
        }
    }

    // 最后按规范代码或母语名精确匹配
    // Finally match exactly by canonical code or native name
    for (std::size_t i = 0; i < kSupportedLanguages.size(); ++i) {
        if (norm == NormalizeLang(kSupportedLanguages[i].code) || codeOrName == kSupportedLanguages[i].native_name) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

// 按代码/名称查找语言描述符（内部委托给 FindLanguageOptionIndex）
// Look up a language descriptor by code/name (delegates to FindLanguageOptionIndex)
const LanguageDescriptor& I18nManager::FindLanguageDescriptor(std::string_view codeOrName) {
    return kSupportedLanguages[static_cast<std::size_t>(FindLanguageOptionIndex(codeOrName))];
}

// 把任意输入规范化为标准语言代码（如 en -> eng）
// Canonicalize any input into a standard language code (e.g. en -> eng)
std::string I18nManager::CanonicalizeLanguageCode(std::string_view codeOrName) {
    return kSupportedLanguages[static_cast<std::size_t>(FindLanguageOptionIndex(codeOrName))].code;
}

// 读取用户默认系统区域名，并映射为游戏支持的语言代码
// Read the user's default locale name and map it to a supported game language code
std::string I18nManager::ResolveSystemLanguageCode() {
    std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> locale{};
    // 获取系统区域名失败时默认英语
    // Default to English when the system locale name cannot be obtained
    if (GetUserDefaultLocaleName(locale.data(), static_cast<int>(locale.size())) <= 0) {
        return "eng";
    }
    std::string loc;
    for (const wchar_t* p = locale.data(); *p; ++p) {
        loc.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p <= 0x7f ? *p : 0))));
    }
    // 按前缀归类到游戏支持的 15 种语言之一
    // Classify by prefix into one of the 15 supported game languages
    if (loc.starts_with("zh-hant") || loc.starts_with("zh-tw") || loc.starts_with("zh-hk") || loc.starts_with("zh-mo")) return "zho-tw";
    if (loc.starts_with("zh")) return "zho-cn";
    if (loc.starts_with("ko")) return "kor";
    if (loc.starts_with("ja")) return "jpn";
    if (loc.starts_with("de")) return "ger";
    if (loc.starts_with("fr")) return "fre";
    if (loc.starts_with("es-mx") || loc.starts_with("es-419")) return "spa-mx";
    if (loc.starts_with("es")) return "spa-es";
    if (loc.starts_with("pt")) return "por-br";
    if (loc.starts_with("ru")) return "rus";
    if (loc.starts_with("it")) return "ita";
    if (loc.starts_with("pl")) return "pol";
    if (loc.starts_with("tr")) return "tur";
    if (loc.starts_with("ar")) return "ara";
    // 不支持的区域一律回退英语
    // Unsupported locales fall back to English
    return "eng";
}

// 从游戏 user_engine_option_save.xml 中解析 _textLanguage 属性值（若不存在或未识别则返回空串）
// Parse the _textLanguage attribute value from the game's user_engine_option_save.xml (returns empty if missing/unrecognized)
std::string I18nManager::ParseGameLanguageFromOptionXml(std::string_view xmlText) {
    const std::size_t keyPos = xmlText.find("Name=\"_textLanguage\"");
    if (keyPos == std::string_view::npos) return {};
    const std::size_t tagEnd = xmlText.find('>', keyPos);
    const std::size_t searchEnd = (tagEnd == std::string_view::npos) ? xmlText.size() : tagEnd;
    const std::string_view tagSlice = xmlText.substr(keyPos, searchEnd - keyPos);
    const std::size_t valPos = tagSlice.find("_value=\"");
    if (valPos == std::string_view::npos) return {};
    const std::size_t valStart = valPos + 8;
    const std::size_t valEnd = tagSlice.find('"', valStart);
    if (valEnd == std::string_view::npos || valEnd <= valStart) return {};
    const std::string_view raw = tagSlice.substr(valStart, valEnd - valStart);
    const int idx = FindLanguageOptionIndex(raw);
    return (idx > 0) ? std::string(kSupportedLanguages[static_cast<std::size_t>(idx)].code) : std::string();
}

// 查找最新的 user_engine_option_save.xml 路径（优先 Pearl Abyss\CD\save，兼容旧路径 Pearl Abyss\save）
// Locate the newest user_engine_option_save.xml path (preferring Pearl Abyss\CD\save, falling back to Pearl Abyss\save)
std::filesystem::path FindGameOptionXmlPath() {
    wchar_t localAppData[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    const std::filesystem::path base(localAppData);
    const std::array<std::filesystem::path, 2> candidates = {
        base / L"Pearl Abyss" / L"CD" / L"save" / L"user_engine_option_save.xml",
        base / L"Pearl Abyss" / L"save" / L"user_engine_option_save.xml"
    };
    std::filesystem::path bestPath;
    std::filesystem::file_time_type bestTime{};
    for (const auto& cand : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(cand, ec)) {
            const auto wt = std::filesystem::last_write_time(cand, ec);
            if (bestPath.empty() || (!ec && wt > bestTime)) {
                bestPath = cand;
                bestTime = wt;
            }
        }
    }
    return bestPath;
}

// 解析游戏选项文件所在目录（若文件尚未生成但目录已存在，也返回对应目录以支持监听）
// Resolve the directory containing the game option XML (returns the directory if it exists even before the file is created)
std::wstring I18nManager::ResolveGameOptionDirectory() {
    const std::filesystem::path xmlPath = FindGameOptionXmlPath();
    if (!xmlPath.empty()) return xmlPath.parent_path().wstring();

    wchar_t localAppData[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    const std::filesystem::path base(localAppData);
    std::error_code ec;
    const std::filesystem::path cdSave = base / L"Pearl Abyss" / L"CD" / L"save";
    if (std::filesystem::is_directory(cdSave, ec)) return cdSave.wstring();
    const std::filesystem::path legacySave = base / L"Pearl Abyss" / L"save";
    if (std::filesystem::is_directory(legacySave, ec)) return legacySave.wstring();
    return {};
}

// 检测游戏当前语言：读取 user_engine_option_save.xml 的 _textLanguage，缺失时回退 Windows 系统区域
// Detect the game's active language: read _textLanguage from user_engine_option_save.xml, falling back to Windows locale
std::string I18nManager::DetectGameLanguageCode() {
    const std::filesystem::path xmlPath = FindGameOptionXmlPath();
    if (!xmlPath.empty()) {
        std::ifstream ifs(xmlPath, std::ios::binary);
        if (ifs) {
            std::ostringstream oss;
            oss << ifs.rdbuf();
            const std::string xmlLang = ParseGameLanguageFromOptionXml(oss.str());
            if (!xmlLang.empty()) return xmlLang;
        }
    }
    // 选项文件缺失或未显式设置语言时回退 Windows 系统区域语言
    // Fall back to the Windows user locale when the option file is missing or omits _textLanguage
    return ResolveSystemLanguageCode();
}

// 重新检测游戏语言并在变化时同步到 m_game_lang；返回当前生效语言是否发生变化
// Re-detect the game language and sync m_game_lang on change; returns true if the active language changed
bool I18nManager::RefreshDetectedGameLanguage() {
    const std::string detected = DetectGameLanguageCode();
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string prevActive = m_active_lang;
    m_game_lang = detected;
    if (!m_manual_override) {
        m_active_lang = m_game_lang;
    }
    return m_active_lang != prevActive;
}

// 单例访问
// Singleton access
I18nManager& I18nManager::Instance() {
    static I18nManager s_instance;
    return s_instance;
}

// 构造时优先检测游戏内语言（失败回退 Windows 系统语言）并载入内置文案表
// On construction, detect the in-game language first (falling back to Windows locale) and load the built-in string table
I18nManager::I18nManager() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_game_lang = DetectGameLanguageCode();
    m_active_lang = m_game_lang;
    EnsureBuiltinLocked();
}

// 把 kBuiltinRows 载入 m_table：第 0 列作为 "default"，其余按 kGameLangs 作为键
// Load kBuiltinRows into m_table: column 0 becomes "default", the rest are keyed by kGameLangs
void I18nManager::EnsureBuiltinLocked() {
    if (m_builtin_loaded) return;
    m_table.clear();
    for (const auto& row : kBuiltinRows) {
        auto& entry = m_table[row.key];
        entry["default"] = row.texts[0];
        for (std::size_t i = 0; i < kGameLangs.size(); ++i) {
            entry[kGameLangs[i]] = row.texts[i];
        }
    }
    m_builtin_loaded = true;
}

// 设置游戏语言（传空则跟随系统）；未手动覆盖时同步更新生效语言
// Set the game language (empty = follow the system); syncs the active language unless manually overridden
void I18nManager::SetActiveLanguage(std::string_view lang_code) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_game_lang = lang_code.empty() ? ResolveSystemLanguageCode() : CanonicalizeLanguageCode(lang_code);
    if (m_game_lang == "Auto") m_game_lang = ResolveSystemLanguageCode();
    if (!m_manual_override) {
        m_active_lang = m_game_lang;
    }
}

// 手动覆盖生效语言；"Auto" 表示取消覆盖、恢复跟随游戏语言
// Manually override the active language; "Auto" clears the override and follows the game language again
void I18nManager::SetManualLanguageOverride(std::string_view lang_code) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string canon = CanonicalizeLanguageCode(lang_code);
    if (canon == "Auto") {
        m_manual_override = false;
        m_active_lang = m_game_lang;
    } else {
        m_manual_override = true;
        m_active_lang = canon;
    }
}

// 返回当前生效的语言代码
// Return the currently active language code
std::string I18nManager::GetActiveLanguage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_active_lang;
}

// 按 key 取当前生效语言的文案；缺失时依次回退 "default" 和调用方给的 fallback
// Get the text for key in the active language; falls back to "default", then to the caller's fallback
std::string I18nManager::GetText(std::string_view key, const char* fallback) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_table.find(std::string(key));
    if (it != m_table.end()) {
        const auto& lang_map = it->second;
        if (auto lit = lang_map.find(m_active_lang); lit != lang_map.end() && !lit->second.empty()) {
            return lit->second;
        }
        if (auto dit = lang_map.find("default"); dit != lang_map.end() && !dit->second.empty()) {
            return dit->second;
        }
    }
    return fallback ? std::string(fallback) : std::string();
}

// 按指定语言取文案（空或 "Auto" 表示当前生效语言）；缺失时回退 "default"/fallback
// Get the text for key in the given language (empty or "Auto" = active language); falls back to "default"/fallback
std::string I18nManager::GetTextForLanguage(std::string_view lang_code, std::string_view key, const char* fallback) const {
    const std::string canon = lang_code.empty() ? std::string() : CanonicalizeLanguageCode(lang_code);
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string& target = (canon.empty() || canon == "Auto") ? m_active_lang : canon;
    auto it = m_table.find(std::string(key));
    if (it != m_table.end()) {
        const auto& lang_map = it->second;
        if (auto lit = lang_map.find(target); lit != lang_map.end() && !lit->second.empty()) {
            return lit->second;
        }
        if (auto dit = lang_map.find("default"); dit != lang_map.end() && !dit->second.empty()) {
            return dit->second;
        }
    }
    return fallback ? std::string(fallback) : std::string();
}

// 查找 key 的文案并返回内部指针；不存在时返回 nullptr
// Look up key's text and return an internal pointer; nullptr when missing
const char* I18nManager::FindText(std::string_view key) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_table.find(std::string(key));
    if (it == m_table.end()) return nullptr;

    const auto& lang_map = it->second;
    if (auto lit = lang_map.find(m_active_lang); lit != lang_map.end() && !lit->second.empty()) {
        return lit->second.c_str();
    }
    if (auto dit = lang_map.find("default"); dit != lang_map.end()) {
        return dit->second.c_str();
    }
    return nullptr;
}

// FindText 的便捷封装：结果为空时返回 fallback
// Convenience wrapper around FindText: returns fallback when the result is empty
const char* I18nManager::FindTextOr(std::string_view key, const char* fallback) const {
    const char* found = FindText(key);
    return (found && found[0]) ? found : fallback;
}

} // namespace cmm 命名空间结束
// end of namespace cmm
