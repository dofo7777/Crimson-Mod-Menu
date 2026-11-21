#include "cmm_i18n.h"

#include <array>
#include <cctype>

namespace cmm {
namespace {

std::string NormalizeLang(std::string_view code) {
    std::string out(code);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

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
        "cmm_keybind_listening",
        {
            "Listening...", "等待按键...", "等待按鍵...", "입력 대기 중...", "入力待機中...",
            "Warte auf Eingabe...", "En attente...", "Esperando tecla...", "Esperando tecla...", "Aguardando...",
            "Ожидание...", "In attesa...", "Oczekiwanie...", "Tuş bekleniyor...", "جارٍ الانتظار..."
        }
    },
    {
        "cmm_keybind_hint",
        {
            "Press a key or gamepad combo to bind. Esc cancels, Delete clears.",
            "按下键盘或手柄组合键以绑定，Esc 取消，Delete 清除。",
            "按下鍵盤或手把組合鍵以綁定，Esc 取消，Delete 清除。",
            "바인딩할 키 또는 게임패드 조합을 누르세요. Esc 취소, Delete 초기화.",
            "割り当てるキーまたはコントローラー操作を押してください。Escでキャンセル、Deleteで解除。",
            "Taste oder Gamepad-Kombination drücken. Esc: Abbrechen, Entf: Löschen.",
            "Appuyez sur une touche ou combinaison manette. Échap: annuler, Suppr: effacer.",
            "Pulsa una tecla o combinación de mando. Esc cancela, Supr borra.",
            "Presiona una tecla o combinación de control. Esc cancela, Supr borra.",
            "Pressione uma tecla ou combinação no controle. Esc cancela, Delete limpa.",
            "Нажмите клавишу или комбинацию геймпада. Esc — отмена, Delete — очистить.",
            "Premi un tasto o una combinazione gamepad. Esc annulla, Canc rimuove.",
            "Naciśnij klawisz lub kombinację na padzie. Esc anuluje, Delete czyści.",
            "Atamak için bir tuşa veya oyun kolu kombinasyonuna basın. Esc iptal, Delete temizler.",
            "اضغط على مفتاح أو تركيبة ذراع تحكم للتعيين. Esc للإلغاء، Delete للمسح."
        }
    },
    {
        "cmm_inline_edit_hint",
        {
            "Edit text, select Apply to save, or Back to cancel.",
            "编辑文本后选择确认保存，或返回取消。",
            "編輯文字後選擇確認儲存，或返回取消。",
            "텍스트를 편집한 후 적용으로 저장하거나 뒤로 가기로 취소하세요.",
            "テキストを編集し、適用で保存または戻るでキャンセルします。",
            "Text bearbeiten, mit Anwenden speichern oder mit Zurück abbrechen.",
            "Modifiez le texte, validez pour enregistrer ou retour pour annuler.",
            "Edita el texto, selecciona Aplicar para guardar o Volver para cancelar.",
            "Edita el texto, selecciona Aplicar para guardar o Volver para cancelar.",
            "Edite o texto, selecione Aplicar para salvar ou Voltar para cancelar.",
            "Измените текст, выберите Применить для сохранения или Назад для отмены.",
            "Modifica il testo, seleziona Applica per salvare o Indietro per annullare.",
            "Edytuj tekst, wybierz Zastosuj, aby zapisać, lub Wróć, aby anulować.",
            "Metni düzenleyin, kaydetmek için Uygula veya iptal için Geri seçin.",
            "عدّل النص ثم اختر تطبيق للحفظ أو رجوع للإلغاء."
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
    }
};

} // namespace

I18nManager& I18nManager::Instance() {
    static I18nManager s_instance;
    return s_instance;
}

I18nManager::I18nManager() {
    std::lock_guard<std::mutex> lock(m_mutex);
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
    m_game_lang = NormalizeLang(lang_code);
    if (!m_manual_override) {
        m_active_lang = m_game_lang;
    }
}

void I18nManager::SetManualLanguageOverride(std::string_view lang_code) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string norm = NormalizeLang(lang_code);
    if (norm.empty() || norm == "auto") {
        m_manual_override = false;
        m_active_lang = m_game_lang;
    } else {
        m_manual_override = true;
        m_active_lang = norm;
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
