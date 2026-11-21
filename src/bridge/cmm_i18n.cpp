#include "cmm_i18n.h"

#include <windows.h>

#include <array>
#include <cctype>

namespace cmm {
namespace {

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

// 游戏支持的全部 15 种语言代码（顺序与表格列一一对应）
constexpr std::array<const char*, 15> kGameLangs = {
    "eng", "zho-cn", "zho-tw", "kor", "jpn",
    "ger", "fre", "spa-es", "spa-mx", "por-br",
    "rus", "ita", "pol", "tur", "ara"
};

struct BuiltinL10nRow {
    const char* key;
    std::array<const char*, 15> texts;
};

constexpr BuiltinL10nRow kBuiltinRows[] = {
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
            "Auto (System / Game)", "自动（跟随系统/游戏）", "自動（跟隨系統/遊戲）", "자동 (시스템/게임)", "自動 (システム/ゲーム)",
            "Automatisch (System/Spiel)", "Automatique (Système/Jeu)", "Automático (Sistema/Juego)", "Automático (Sistema/Juego)", "Automático (Sistema/Jogo)",
            "Авто (система/игра)", "Automatico (Sistema/Gioco)", "Automatyczny (System/Gra)", "Otomatik (Sistem/Oyun)", "تلقائي (النظام/اللعبة)"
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
        "cmm_keybind_listening",
        {
            "Listening...", "等待按键...", "等待按鍵...", "입력 대기 중...", "入力待機中...",
            "Warte auf Eingabe...", "En attente...", "Esperando tecla...", "Esperando tecla...", "Aguardando...",
            "Ожидание...", "In attesa...", "Oczekiwanie...", "Tuş bekleniyor...", "جارٍ الانتظار..."
        }
    },
    {
        "cmm_keybind_hint_keyboard",
        {
            "Press a keyboard key or combo to bind  |  Esc: Cancel  |  Delete: Clear",
            "按下键盘按键或组合键以绑定  |  Esc 取消  |  Delete 清除",
            "按下鍵盤按鍵或組合鍵以綁定  |  Esc 取消  |  Delete 清除",
            "바인딩할 키보드 키 또는 조합을 누르세요  |  Esc 취소  |  Delete 초기화",
            "割り当てるキーボードキーを押してください  |  Esc: キャンセル  |  Delete: 解除",
            "Taste oder Tastenkombination drücken  |  Esc: Abbrechen  |  Entf: Löschen",
            "Appuyez sur une touche ou combinaison  |  Échap : Annuler  |  Suppr : Effacer",
            "Pulsa una tecla o combinación  |  Esc: Cancelar  |  Supr: Borrar",
            "Presiona una tecla o combinación  |  Esc: Cancelar  |  Supr: Borrar",
            "Pressione uma tecla ou combinação  |  Esc: Cancelar  |  Delete: Limpar",
            "Нажмите клавишу или комбинацию  |  Esc — отмена  |  Delete — очистить",
            "Premi un tasto o combinazione  |  Esc: Annulla  |  Canc: Rimuovi",
            "Naciśnij klawisz lub kombinację  |  Esc: Anuluj  |  Delete: Wyczyść",
            "Bir klavye tuşuna veya kombinasyonuna basın  |  Esc: İptal  |  Delete: Temizle",
            "اضغط على مفتاح لوحة المفاتيح للتعيين  |  Esc: إلغاء  |  Delete: مسح"
        }
    },
    {
        "cmm_keybind_hint_gamepad",
        {
            "Press gamepad button(s) to bind  |  Esc: Cancel  |  Delete: Clear",
            "按下手柄按键或组合键以绑定  |  Esc 取消  |  Delete 清除",
            "按下手把按鍵或組合鍵以綁定  |  Esc 取消  |  Delete 清除",
            "바인딩할 게임패드 버튼을 누르세요  |  Esc 취소  |  Delete 초기화",
            "割り当てるコントローラー操作を押してください  |  Esc: キャンセル  |  Delete: 解除",
            "Gamepad-Taste(n) drücken  |  Esc: Abbrechen  |  Entf: Löschen",
            "Appuyez sur un ou plusieurs boutons manette  |  Échap : Annuler  |  Suppr : Effacer",
            "Pulsa botón(es) del mando  |  Esc: Cancelar  |  Supr: Borrar",
            "Presiona botón(es) del control  |  Esc: Cancelar  |  Supr: Borrar",
            "Pressione botão(ões) do controle  |  Esc: Cancelar  |  Delete: Limpar",
            "Нажмите кнопку или комбинацию геймпада  |  Esc — отмена  |  Delete — очистить",
            "Premi uno o più pulsanti del gamepad  |  Esc: Annulla  |  Canc: Rimuovi",
            "Naciśnij przycisk(i) na padzie  |  Esc: Anuluj  |  Delete: Wyczyść",
            "Oyun kolu tuşlarına basın  |  Esc: İptal  |  Delete: Temizle",
            "اضغط على أزرار ذراع التحكم للتعيين  |  Esc: إلغاء  |  Delete: مسح"
        }
    },
    {
        "cmm_edit_hint_single",
        {
            "Edit text: Enter to save, Shift+Enter for newline, Esc to cancel. Supports IME & clipboard.",
            "编辑文本：Enter 保存，Shift+Enter 换行，Esc 取消，支持中文输入法与剪贴板。",
            "編輯文字：Enter 儲存，Shift+Enter 換行，Esc 取消，支援輸入法與剪貼簿。",
            "텍스트 편집: Enter 저장, Shift+Enter 줄바꿈, Esc 취소. IME 및 클립보드 지원.",
            "テキスト編集: Enterで保存、Shift+Enterで改行、Escでキャンセル。IME・クリップボード対応。",
            "Text bearbeiten: Enter zum Speichern, Shift+Enter für Zeilenumbruch, Esc zum Abbrechen.",
            "Édition : Entrée pour enregistrer, Maj+Entrée pour nouvelle ligne, Échap pour annuler.",
            "Editar texto: Enter guarda, Shift+Enter nueva línea, Esc cancela.",
            "Editar texto: Enter guarda, Shift+Enter nueva línea, Esc cancela.",
            "Editar texto: Enter salva, Shift+Enter nova linha, Esc cancela.",
            "Редактирование: Enter — сохранить, Shift+Enter — перенос, Esc — отмена.",
            "Modifica testo: Invio salva, Shift+Invio a capo, Esc annulla.",
            "Edycja: Enter zapisuje, Shift+Enter nowa linia, Esc anuluje.",
            "Metin düzenle: Kaydetmek için Enter, yeni satır Shift+Enter, iptal Esc.",
            "تعديل النص: Enter للحفظ، Shift+Enter لسطر جديد، Esc للإلغاء."
        }
    },
    {
        "cmm_edit_hint_multi",
        {
            "Multiline edit: Enter for newline, Ctrl+Enter or click outside to save, Esc to cancel.",
            "编辑多行文本：Enter 换行，Ctrl+Enter 或点击外部保存，Esc 取消。",
            "編輯多行文字：Enter 換行，Ctrl+Enter 或點擊外部儲存，Esc 取消。",
            "여러 줄 편집: Enter 줄바꿈, Ctrl+Enter 또는 바깥 클릭으로 저장, Esc 취소.",
            "複数行編集: Enterで改行、Ctrl+Enterまたは枠外クリックで保存、Escでキャンセル。",
            "Mehrzeilig: Enter für Zeilenumbruch, Strg+Enter zum Speichern, Esc zum Abbrechen.",
            "Multiligne : Entrée nouvelle ligne, Ctrl+Entrée ou clic extérieur pour enregistrer, Échap annuler.",
            "Multilínea: Enter nueva línea, Ctrl+Enter o clic fuera para guardar, Esc cancela.",
            "Multilínea: Enter nueva línea, Ctrl+Enter o clic fuera para guardar, Esc cancela.",
            "Multilinha: Enter nova linha, Ctrl+Enter ou clique fora para salvar, Esc cancela.",
            "Многострочный ввод: Enter — перенос, Ctrl+Enter или клик вне поля — сохранить, Esc — отмена.",
            "Multiriga: Invio a capo, Ctrl+Invio o clic fuori per salvare, Esc annulla.",
            "Wielowierszowy: Enter nowa linia, Ctrl+Enter lub kliknięcie poza polem zapisuje, Esc anuluje.",
            "Çok satırlı: Yeni satır Enter, kaydetmek için Ctrl+Enter veya dışarı tıkla, iptal Esc.",
            "تحرير متعدد الأسطر: Enter لسطر جديد، Ctrl+Enter للحفظ، Esc للإلغاء."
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
    }
};

} // namespace

const std::array<LanguageDescriptor, 16>& I18nManager::GetSupportedLanguages() {
    return kSupportedLanguages;
}

int I18nManager::FindLanguageOptionIndex(std::string_view codeOrName) {
    const std::string norm = NormalizeLang(codeOrName);
    if (norm.empty() || norm == "auto" || norm == "automatic" || norm == "default" || norm == "system") return 0;
    if (norm == "zh" || norm == "zh-cn" || norm == "zh-hans" || norm == "zh-sg" || norm == "zho-cn" || norm == "simplifiedchinese") return 1;
    if (norm == "zh-tw" || norm == "zh-hk" || norm == "zh-mo" || norm == "zh-hant" || norm == "zho-tw" || norm == "traditionalchinese") return 2;
    if (norm == "en" || norm == "en-us" || norm == "en-gb" || norm == "eng" || norm == "english") return 3;
    if (norm == "ko" || norm == "ko-kr" || norm == "kor" || norm == "korean") return 4;
    if (norm == "ja" || norm == "ja-jp" || norm == "jp" || norm == "jpn" || norm == "japanese") return 5;
    if (norm == "de" || norm == "de-de" || norm == "ger" || norm == "deu" || norm == "german") return 6;
    if (norm == "fr" || norm == "fr-fr" || norm == "fre" || norm == "fra" || norm == "french") return 7;
    if (norm == "es" || norm == "es-es" || norm == "spa-es" || norm == "spanish") return 8;
    if (norm == "es-mx" || norm == "es-419" || norm == "spa-mx") return 9;
    if (norm == "pt" || norm == "pt-br" || norm == "pt-pt" || norm == "por-br" || norm == "brazilianportuguese" || norm == "portuguese") return 10;
    if (norm == "ru" || norm == "ru-ru" || norm == "rus" || norm == "russian") return 11;
    if (norm == "it" || norm == "it-it" || norm == "ita" || norm == "italian") return 12;
    if (norm == "pl" || norm == "pl-pl" || norm == "pol" || norm == "polish") return 13;
    if (norm == "tr" || norm == "tr-tr" || norm == "tur" || norm == "turkish") return 14;
    if (norm == "ar" || norm == "ar-sa" || norm == "ara" || norm == "arabic") return 15;

    for (const auto& row : kBuiltinRows) {
        if (std::strcmp(row.key, "cmm_lang_auto") == 0) {
            for (const char* t : row.texts) {
                if (t && codeOrName == t) return 0;
            }
            break;
        }
    }

    for (std::size_t i = 0; i < kSupportedLanguages.size(); ++i) {
        if (norm == NormalizeLang(kSupportedLanguages[i].code) || codeOrName == kSupportedLanguages[i].native_name) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

const LanguageDescriptor& I18nManager::FindLanguageDescriptor(std::string_view codeOrName) {
    return kSupportedLanguages[static_cast<std::size_t>(FindLanguageOptionIndex(codeOrName))];
}

std::string I18nManager::CanonicalizeLanguageCode(std::string_view codeOrName) {
    return kSupportedLanguages[static_cast<std::size_t>(FindLanguageOptionIndex(codeOrName))].code;
}

std::string I18nManager::ResolveSystemLanguageCode() {
    std::array<wchar_t, LOCALE_NAME_MAX_LENGTH> locale{};
    if (GetUserDefaultLocaleName(locale.data(), static_cast<int>(locale.size())) <= 0) {
        return "eng";
    }
    std::string loc;
    for (const wchar_t* p = locale.data(); *p; ++p) {
        loc.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p <= 0x7f ? *p : 0))));
    }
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
    return "eng";
}

I18nManager& I18nManager::Instance() {
    static I18nManager s_instance;
    return s_instance;
}

I18nManager::I18nManager() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_game_lang = ResolveSystemLanguageCode();
    m_active_lang = m_game_lang;
    EnsureBuiltinLocked();
}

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

void I18nManager::SetActiveLanguage(std::string_view lang_code) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_game_lang = lang_code.empty() ? ResolveSystemLanguageCode() : CanonicalizeLanguageCode(lang_code);
    if (m_game_lang == "Auto") m_game_lang = ResolveSystemLanguageCode();
    if (!m_manual_override) {
        m_active_lang = m_game_lang;
    }
}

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

std::string I18nManager::GetActiveLanguage() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_active_lang;
}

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

const char* I18nManager::FindTextOr(std::string_view key, const char* fallback) const {
    const char* found = FindText(key);
    return (found && found[0]) ? found : fallback;
}

} // namespace cmm
