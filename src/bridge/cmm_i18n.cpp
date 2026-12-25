// Crimson Mod Menu 内置国际化（i18n）实现：语言代码规范化、系统语言解析与内置多语言文案表
// Crimson Mod Menu built-in i18n implementation: language-code normalization, system-locale resolution, and the built-in localization table
#include "cmm_i18n.h"
#include "crimson_mod_menu.hpp"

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

namespace lang = crimson::language;

// 菜单可选的 16 种语言（含 Auto）：code 为规范代码，native_name 为母语名称
// The 16 selectable languages (including Auto): code is the canonical code, native_name the endonym
constexpr std::array<LanguageDescriptor, 16> kSupportedLanguages = {{
    { "Auto",   "Auto" },
    { lang::SimplifiedChinese,    "简体中文" },
    { lang::TraditionalChinese,   "繁體中文" },
    { lang::English,              "English" },
    { lang::Korean,               "한국어" },
    { lang::Japanese,             "日本語" },
    { lang::German,               "Deutsch" },
    { lang::French,               "Français" },
    { lang::SpanishSpain,         "Español (España)" },
    { lang::SpanishMexico,        "Español (México)" },
    { lang::BrazilianPortuguese,  "Português (Brasil)" },
    { lang::Russian,              "Русский" },
    { lang::Italian,              "Italiano" },
    { lang::Polish,               "Polski" },
    { lang::Turkish,              "Türkçe" },
    { lang::Arabic,               "العربية" }
}};

// 游戏支持的全部 15 种语言代码（顺序与 kBuiltinRows 各行的语言列一一对应）
// All 15 language codes supported by the game (order matches the per-language columns of kBuiltinRows)
constexpr auto kGameLangs = [] {
    std::array<const char*, std::size(lang::Languages)> codes{};
    for (std::size_t i = 0; i < codes.size(); ++i) codes[i] = lang::Languages[i].code;
    return codes;
}();
static_assert(kGameLangs.size() == 15);

// 一行内置文案：key + 按 kGameLangs 顺序排列的 15 种语言文本（第 0 列同时用作 "default"）
// One built-in string row: key + 15 texts ordered like kGameLangs (column 0 doubles as "default")
struct BuiltinL10nRow {
    const char* key;
    std::array<const char*, 15> texts;
};

constexpr auto SameText(const char* text) {
    std::array<const char*, kGameLangs.size()> translations{};
    translations.fill(text);
    return translations;
}

// 内置多语言文案总表：菜单 UI 用到的全部键
// Master table of built-in localized strings for every key used by the menu UI
constexpr BuiltinL10nRow kBuiltinRows[] = {
    { "cmm_renderer_title", {
        "Overlay renderer (restart required)", "叠加层渲染后端（需要重启游戏）", "疊加層算繪後端（需要重新啟動遊戲）", "오버레이 렌더러 (게임 재시작 필요)", "オーバーレイ描画方式（ゲームの再起動が必要）",
        "Overlay-Renderer (Neustart erforderlich)", "Rendu de la superposition (redémarrage requis)", "Renderizado de superposición (requiere reinicio)", "Renderizado de superposición (requiere reinicio)", "Renderização da sobreposição (requer reinício)",
        "Рендерер оверлея (требуется перезапуск)", "Rendering overlay (riavvio richiesto)", "Renderer nakładki (wymaga ponownego uruchomienia)", "Katman işleyicisi (yeniden başlatma gerekir)", "عارض التراكب (يتطلب إعادة تشغيل اللعبة)"
    } },
    { "cmm_renderer_description", {
        "Present is the default. If the menu or a mod overlay does not display correctly, select DirectComposition. Save your changes and restart the game.",
        "默认使用 Present。如果菜单或模组叠加层显示异常，可以切换到 DirectComposition。保存设置后，重启游戏即可生效。",
        "預設使用 Present。如果選單或模組疊加層顯示異常，可以切換至 DirectComposition。儲存設定後，重新啟動遊戲即可生效。",
        "기본값은 Present입니다. 메뉴나 모드 오버레이가 제대로 표시되지 않으면 DirectComposition을 선택하세요. 설정을 저장한 뒤 게임을 다시 시작하세요.",
        "初期設定は Present です。メニューや MOD のオーバーレイが正しく表示されない場合は、DirectComposition に切り替えてください。設定を保存してゲームを再起動すると反映されます。",
        "Standardmäßig wird Present verwendet. Falls das Menü oder ein Mod-Overlay fehlerhaft angezeigt wird, wähle DirectComposition. Speichere die Einstellungen und starte das Spiel neu.",
        "Present est utilisé par défaut. Si le menu ou la superposition d’un mod s’affiche mal, sélectionnez DirectComposition. Enregistrez les réglages et redémarrez le jeu.",
        "La opción predeterminada es Present. Si el menú o la superposición de un mod no se muestra correctamente, selecciona DirectComposition. Guarda los cambios y reinicia el juego.",
        "La opción predeterminada es Present. Si el menú o la superposición de un mod no se muestra correctamente, selecciona DirectComposition. Guarda los cambios y reinicia el juego.",
        "Present é a opção padrão. Se o menu ou a sobreposição de um mod não aparecer corretamente, selecione DirectComposition. Salve as alterações e reinicie o jogo.",
        "По умолчанию используется Present. Если меню или оверлей мода отображается некорректно, выберите DirectComposition. Сохраните настройки и перезапустите игру.",
        "Present è l’opzione predefinita. Se il menu o la sovrimpressione di una mod non viene visualizzato correttamente, seleziona DirectComposition. Salva le modifiche e riavvia il gioco.",
        "Domyślnie używany jest Present. Jeśli menu lub nakładka moda wyświetla się nieprawidłowo, wybierz DirectComposition. Zapisz ustawienia i uruchom grę ponownie.",
        "Varsayılan seçenek Present'tir. Menü veya bir modun katmanı düzgün görüntülenmiyorsa DirectComposition'ı seçin. Ayarları kaydedip oyunu yeniden başlatın.",
        "الخيار الافتراضي هو Present. إذا لم تظهر القائمة أو طبقة أحد التعديلات بشكل صحيح، فاختر DirectComposition. احفظ الإعدادات ثم أعد تشغيل اللعبة."
    } },
    { "cmm_renderer_present", SameText("Present") },
    { "cmm_renderer_dcomp", SameText("DirectComposition") },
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
        "cmm_radial_open_menu",
        {
            "Open Mod Menu", "打开模组菜单", "開啟模組選單", "모드 메뉴 열기", "MODメニューを開く",
            "Mod-Menü öffnen", "Ouvrir le menu des mods", "Abrir menú de mods", "Abrir menú de mods", "Abrir menu de mods",
            "Открыть меню модов", "Apri menu mod", "Otwórz menu modów", "Mod Menüsünü Aç", "فتح قائمة التعديلات"
        }
    },
    {
        "cmm_radial_add",
        {
            "Add", "添加", "新增", "추가", "追加",
            "Hinzufügen", "Ajouter", "Añadir", "Añadir", "Adicionar",
            "Добавить", "Aggiungi", "Dodaj", "Ekle", "إضافة"
        }
    },
    {
        "cmm_radial_add_to_wheel",
        {
            "Add to Wheel", "添加到轮盘", "新增至輪盤", "휠에 추가", "ホイールに追加",
            "Zum Rad hinzufügen", "Ajouter à la roue", "Añadir a la rueda", "Añadir a la rueda", "Adicionar à roda",
            "Добавить в колесо", "Aggiungi alla ruota", "Dodaj do koła", "Çarka Ekle", "إضافة إلى العجلة"
        }
    },
    {
        "cmm_radial_remove_from_wheel",
        {
            "Remove from Wheel", "从轮盘删除", "從輪盤移除", "휠에서 제거", "ホイールから削除",
            "Aus dem Rad entfernen", "Retirer de la roue", "Quitar de la rueda", "Quitar de la rueda", "Remover da roda",
            "Удалить из колеса", "Rimuovi dalla ruota", "Usuń z koła", "Çarktan Kaldır", "إزالة من العجلة"
        }
    },
    {
        "cmm_radial_added",
        {
            "Added to the wheel.", "已添加到轮盘。", "已新增至輪盤。", "휠에 추가했습니다.", "ホイールに追加しました。",
            "Zum Rad hinzugefügt.", "Ajouté à la roue.", "Añadido a la rueda.", "Añadido a la rueda.", "Adicionado à roda.",
            "Добавлено в колесо.", "Aggiunto alla ruota.", "Dodano do koła.", "Çarka eklendi.", "تمت الإضافة إلى العجلة."
        }
    },
    {
        "cmm_radial_removed",
        {
            "Removed from the wheel.", "已从轮盘删除。", "已從輪盤移除。", "휠에서 제거했습니다.", "ホイールから削除しました。",
            "Aus dem Rad entfernt.", "Retiré de la roue.", "Quitado de la rueda.", "Quitado de la rueda.", "Removido da roda.",
            "Удалено из колеса.", "Rimosso dalla ruota.", "Usunięto z koła.", "Çarktan kaldırıldı.", "تمت الإزالة من العجلة."
        }
    },
    {
        "cmm_radial_selection_hint",
        {
            "Add a mod, or open it to choose a control.", "选择模组直接添加，或打开模组选择控件。", "選擇模組直接新增，或開啟模組選擇控制項。",
            "모드를 추가하거나 열어서 컨트롤을 선택하세요.", "MODを追加するか、開いて操作項目を選択してください。",
            "Füge eine Mod hinzu oder öffne sie, um ein Steuerelement auszuwählen.",
            "Ajoutez un mod ou ouvrez-le pour choisir une commande.",
            "Añade un mod o ábrelo para elegir un control.", "Añade un mod o ábrelo para elegir un control.",
            "Adicione um mod ou abra-o para escolher um controle.", "Добавьте мод или откройте его, чтобы выбрать элемент управления.",
            "Aggiungi un mod o aprilo per scegliere un controllo.", "Dodaj mod lub otwórz go, aby wybrać element sterujący.",
            "Bir mod ekleyin veya bir kontrol seçmek için açın.", "أضف تعديلاً أو افتحه لاختيار عنصر تحكم."
        }
    },
    {
        "cmm_radial_remove",
        {
            "Remove", "移除", "移除", "제거", "削除",
            "Entfernen", "Retirer", "Quitar", "Quitar", "Remover",
            "Удалить", "Rimuovi", "Usuń", "Kaldır", "إزالة"
        }
    },
    {
        "cmm_radial_title",
        {
            "Quick Menu", "快捷菜单", "快捷選單", "빠른 메뉴", "クイックメニュー",
            "Schnellmenü", "Menu rapide", "Menú rápido", "Menú rápido", "Menu rápido",
            "Быстрое меню", "Menu rapido", "Szybkie menu", "Hızlı Menü", "القائمة السريعة"
        }
    },
    {
        "cmm_radial_more",
        {
            "More", "更多", "更多", "더 보기", "次へ",
            "Mehr", "Plus", "Más", "Más", "Mais",
            "Ещё", "Altro", "Więcej", "Daha Fazla", "المزيد"
        }
    },
    {
        "cmm_radial_decrease",
        {
            "Decrease", "减少", "減少", "감소", "減らす",
            "Verringern", "Diminuer", "Reducir", "Reducir", "Diminuir",
            "Уменьшить", "Riduci", "Zmniejsz", "Azalt", "تقليل"
        }
    },
    {
        "cmm_radial_increase",
        {
            "Increase", "增加", "增加", "증가", "増やす",
            "Erhöhen", "Augmenter", "Aumentar", "Aumentar", "Aumentar",
            "Увеличить", "Aumenta", "Zwiększ", "Artır", "زيادة"
        }
    },
    {
        "cmm_radial_empty",
        {
            "No quick settings", "没有可快速调整的设置", "沒有可快速調整的設定", "빠른 설정 없음", "クイック設定はありません",
            "Keine Schnelleinstellungen", "Aucun réglage rapide", "Sin ajustes rápidos", "Sin ajustes rápidos", "Nenhuma configuração rápida",
            "Нет быстрых настроек", "Nessuna impostazione rapida", "Brak szybkich ustawień", "Hızlı ayar yok", "لا توجد إعدادات سريعة"
        }
    },
    {
        "cmm_radial_unsaved",
        {
            "Unsaved changes", "有未保存的更改", "有未儲存的變更", "저장되지 않은 변경 사항", "未保存の変更あり",
            "Ungespeicherte Änderungen", "Modifications non enregistrées", "Cambios sin guardar", "Cambios sin guardar", "Alterações não salvas",
            "Есть несохранённые изменения", "Modifiche non salvate", "Niezapisane zmiany", "Kaydedilmemiş değişiklikler", "تغييرات غير محفوظة"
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
            "Переключить", "Attiva & Disattiva", "Przełącz", "Değiştir", "تبديل"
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
            "Регистр", "Maiusc", "Shift", "Büyük & Küçük", "حالة الأحرف"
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
        "cmm_color_hex_rgb",
        {
            "  Hex (#RRGGBB)", "  十六进制 (Hex)", "  十六進位 (Hex)", "  16진수 (Hex)", "  16進数 (Hex)",
            "  Hex (#RRGGBB)", "  Hex (#RRGGBB)", "  Hex (#RRGGBB)", "  Hex (#RRGGBB)", "  Hex (#RRGGBB)",
            "  Hex (#RRGGBB)", "  Hex (#RRGGBB)", "  Hex (#RRGGBB)", "  Hex (#RRGGBB)", "  Hex (#RRGGBB)"
        }
    },
    {
        "cmm_status_save_failed",
        {
            "Could not save settings. Please try again.", "设置保存失败，请重试。", "設定儲存失敗，請重試。", "설정을 저장하지 못했습니다. 다시 시도하세요.", "設定を保存できませんでした。もう一度お試しください。",
            "Einstellungen konnten nicht gespeichert werden. Bitte erneut versuchen.", "Impossible d’enregistrer les paramètres. Réessayez.", "No se pudieron guardar los ajustes. Inténtalo de nuevo.", "No se pudieron guardar los ajustes. Inténtalo de nuevo.", "Não foi possível salvar as configurações. Tente novamente.",
            "Не удалось сохранить настройки. Повторите попытку.", "Impossibile salvare le impostazioni. Riprova.", "Nie udało się zapisać ustawień. Spróbuj ponownie.", "Ayarlar kaydedilemedi. Lütfen tekrar deneyin.", "تعذر حفظ الإعدادات. يرجى المحاولة مرة أخرى."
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
            "设置已保存，部分更改将在重启游戏后生效。",
            "設定已儲存，部分變更將在重新啟動遊戲後生效。",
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
        "cmm_chart_no_data",
        {
            "No data", "暂无数据", "暫無資料", "데이터 없음", "データなし",
            "Keine Daten", "Aucune donnée", "Sin datos", "Sin datos", "Sem dados",
            "Нет данных", "Nessun dato", "Brak danych", "Veri yok", "لا توجد بيانات"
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
        "cmm_file_loading",
        { "Loading...", "正在加载…", "正在載入…", "불러오는 중...", "読み込み中…", "Wird geladen...", "Chargement...", "Cargando...", "Cargando...", "Carregando...", "Загрузка...", "Caricamento...", "Wczytywanie...", "Yükleniyor...", "جارٍ التحميل..." }
    },
    {
        "cmm_file_unavailable",
        { "The file or folder is unavailable.", "无法访问此文件或文件夹。", "無法存取此檔案或資料夾。", "파일 또는 폴더에 접근할 수 없습니다.", "ファイルまたはフォルダーにアクセスできません。", "Datei oder Ordner nicht verfügbar.", "Fichier ou dossier inaccessible.", "El archivo o carpeta no está disponible.", "El archivo o carpeta no está disponible.", "Arquivo ou pasta indisponível.", "Файл или папка недоступны.", "File o cartella non disponibile.", "Plik lub folder jest niedostępny.", "Dosya veya klasöre erişilemiyor.", "الملف أو المجلد غير متاح." }
    },
    {
        "cmm_file_truncated",
        { "Too many entries: only part of this folder is shown.", "条目过多：仅显示此文件夹的部分内容。", "項目過多：僅顯示此資料夾的部分內容。", "항목이 너무 많아 이 폴더의 일부만 표시됩니다.", "項目が多すぎるため、このフォルダーの一部のみ表示しています。", "Zu viele Einträge: Nur ein Teil dieses Ordners wird angezeigt.", "Trop d'éléments : seule une partie de ce dossier est affichée.", "Demasiados elementos: solo se muestra parte de esta carpeta.", "Demasiados elementos: solo se muestra parte de esta carpeta.", "Itens demais: apenas parte desta pasta é exibida.", "Слишком много элементов: показана только часть папки.", "Troppi elementi: è mostrata solo una parte di questa cartella.", "Zbyt wiele elementów: wyświetlana jest tylko część tego folderu.", "Çok fazla öğe: bu klasörün yalnızca bir kısmı gösteriliyor.", "عناصر كثيرة جدًا: يُعرض جزء فقط من هذا المجلد." }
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
    {
        "cmm_mod_badge_disabled",
        {
            "Disabled", "已禁用", "已停用", "비활성화됨", "無効",
            "Deaktiviert", "Désactivé", "Desactivado", "Desactivado", "Desativado",
            "Отключён", "Disattivata", "Wyłączony", "Devre dışı", "معطّل"
        }
    },
    {
        "cmm_mod_badge_restart",
        {
            "Takes effect after restart", "重启后生效", "重新啟動後生效", "재시작 후 적용", "再起動後に反映",
            "Wirksam nach Neustart", "Effectif après redémarrage", "Se aplica tras reiniciar", "Se aplica al reiniciar", "Aplica-se após reiniciar",
            "Вступит в силу после перезапуска", "Effettivo dopo il riavvio", "Zadziała po ponownym uruchomieniu", "Yeniden başlatınca geçerli", "يسري بعد إعادة التشغيل"
        }
    },
    {
        "cmm_key_mod_enable",
        {
            "Enable", "启用", "啟用", "활성화", "有効にする",
            "Aktivieren", "Activer", "Activar", "Activar", "Ativar",
            "Включить", "Attiva", "Włącz", "Etkinleştir", "تفعيل"
        }
    },
    {
        "cmm_key_mod_disable",
        {
            "Disable", "禁用", "停用", "비활성화", "無効にする",
            "Deaktivieren", "Désactiver", "Desactivar", "Desactivar", "Desativar",
            "Отключить", "Disattiva", "Wyłącz", "Devre dışı bırak", "تعطيل"
        }
    },
    {
        "cmm_status_mod_enabled",
        {
            "Mod enabled.", "模组已启用。", "模組已啟用。", "모드를 활성화했습니다.", "MODを有効にしました。",
            "Mod aktiviert.", "Mod activé.", "Mod activado.", "Mod activado.", "Mod ativado.",
            "Мод включён.", "Mod attivata.", "Mod włączony.", "Mod etkinleştirildi.", "تم تفعيل التعديل."
        }
    },
    {
        "cmm_status_mod_disabled",
        {
            "Mod disabled.", "模组已禁用。", "模組已停用。", "모드를 비활성화했습니다.", "MODを無効にしました。",
            "Mod deaktiviert.", "Mod désactivé.", "Mod desactivado.", "Mod desactivado.", "Mod desativado.",
            "Мод отключён.", "Mod disattivata.", "Mod wyłączony.", "Mod devre dışı bırakıldı.", "تم تعطيل التعديل."
        }
    },
    {
        "cmm_status_mod_disabled_open",
        {
            "This mod is disabled. Enable it to open its settings.", "此模组已禁用，启用后才能打开其设置。", "此模組已停用，啟用後才能開啟其設定。", "이 모드는 비활성화되어 있습니다. 설정을 열려면 활성화하세요.", "このMODは無効です。設定を開くには有効にしてください。",
            "Dieser Mod ist deaktiviert. Aktiviere ihn, um seine Einstellungen zu öffnen.", "Ce mod est désactivé. Activez-le pour ouvrir ses paramètres.", "Este mod está desactivado. Actívalo para abrir sus ajustes.", "Este mod está desactivado. Actívalo para abrir sus ajustes.", "Este mod está desativado. Ative-o para abrir suas configurações.",
            "Этот мод отключён. Включите его, чтобы открыть настройки.", "Questa mod è disattivata. Attivala per aprirne le impostazioni.", "Ten mod jest wyłączony. Włącz go, aby otworzyć jego ustawienia.", "Bu mod devre dışı. Ayarlarını açmak için etkinleştirin.", "هذا التعديل معطّل. فعّله لفتح إعداداته."
        }
    },
    {
        "cmm_restart_mod_toggle",
        {
            "The change to this mod's enabled state will take effect after restarting the game.", "此模组的启用状态更改将在重启游戏后生效。", "此模組的啟用狀態變更將在重新啟動遊戲後生效。", "이 모드의 활성화 상태 변경은 게임을 재시작한 후 적용됩니다.", "このMODの有効・無効の変更はゲームの再起動後に反映されます。",
            "Die Änderung, ob dieser Mod aktiviert ist, wird nach einem Neustart des Spiels wirksam.", "Le changement d'activation de ce mod prendra effet après le redémarrage du jeu.", "El cambio de activación de este mod se aplicará después de reiniciar el juego.", "El cambio de activación de este mod se aplicará después de reiniciar el juego.", "A alteração na ativação deste mod entrará em vigor após reiniciar o jogo.",
            "Изменение состояния этого мода вступит в силу после перезапуска игры.", "La modifica all'attivazione di questa mod avrà effetto dopo il riavvio del gioco.", "Zmiana włączenia tego moda zacznie obowiązywać po ponownym uruchomieniu gry.", "Bu modun etkinlik durumundaki değişiklik oyun yeniden başlatıldıktan sonra geçerli olacak.", "سيسري تغيير حالة تفعيل هذا التعديل بعد إعادة تشغيل اللعبة."
        }
    },
    {
        "cmm_about_open",
        {
            "Open", "打开", "開啟", "열기", "開く",
            "Öffnen", "Ouvrir", "Abrir", "Abrir", "Abrir",
            "Открыть", "Apri", "Otwórz", "Aç", "فتح"
        }
    },
    {
        "cmm_about_link_github",
        {
            "GitHub Repository", "GitHub 仓库", "GitHub 儲存庫", "GitHub 저장소", "GitHub リポジトリ",
            "GitHub-Repository", "Dépôt GitHub", "Repositorio de GitHub", "Repositorio de GitHub", "Repositório GitHub",
            "Репозиторий GitHub", "Repository GitHub", "Repozytorium GitHub", "GitHub Deposu", "مستودع GitHub"
        }
    },
    {
        "cmm_about_link_author",
        {
            "Author Profile", "作者主页", "作者主頁", "작성자 프로필", "作成者プロフィール",
            "Autorenprofil", "Profil de l'auteur", "Perfil del autor", "Perfil del autor", "Perfil do autor",
            "Профиль автора", "Profilo autore", "Profil autora", "Yazar Profili", "ملف المؤلف"
        }
    },
    {
        "cmm_about_link_wiki",
        {
            "Wiki Documentation", "Wiki 文档", "Wiki 文件", "Wiki 문서", "Wiki ドキュメント",
            "Wiki-Dokumentation", "Documentation Wiki", "Documentación Wiki", "Documentación Wiki", "Documentação Wiki",
            "Документация Wiki", "Documentazione Wiki", "Dokumentacja Wiki", "Wiki Belgeleri", "وثائق Wiki"
        }
    },
    {
        "cmm_about_link_discord",
        {
            "Discord Community", "Discord 社区", "Discord 社群", "Discord 커뮤니티", "Discord コミュニティ",
            "Discord-Community", "Communauté Discord", "Comunidad de Discord", "Comunidad de Discord", "Comunidade do Discord",
            "Сообщество Discord", "Community Discord", "Społeczność Discord", "Discord Topluluğu", "مجتمع Discord"
        }
    },
    {
        "cmm_radial_move_prev",
        {
            "Move Forward", "向前移动", "向前移動", "앞으로 이동", "前へ移動",
            "Nach vorne", "Avancer", "Mover adelante", "Mover adelante", "Mover para frente",
            "Вперёд", "Sposta avanti", "Przesuń do przodu", "İleri Taşı", "تحريك للأمام"
        }
    },
    {
        "cmm_radial_move_next",
        {
            "Move Backward", "向后移动", "向後移動", "뒤로 이동", "後ろへ移動",
            "Nach hinten", "Reculer", "Mover atrás", "Mover atrás", "Mover para trás",
            "Назад", "Sposta indietro", "Przesuń do tyłu", "Geri Taşı", "تحريك للخلف"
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
    const auto* language = lang::Find(lang::Normalize(codeOrName));
    for (std::size_t i = 1; i < kSupportedLanguages.size(); ++i) {
        const auto& option = kSupportedLanguages[i];
        if ((language && std::string_view(language->code) == option.code) || codeOrName == option.native_name)
            return static_cast<int>(i);
    }
    return 0; // Auto, including localized Auto labels and unknown input.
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

// 在标签片段内按属性名提取值：与属性顺序无关，支持单双引号及等号两侧空白，属性名前必须是空白或标签起点。
// Extract an attribute value from a tag slice by name: independent of attribute order, supporting both quote styles and whitespace around '=', with the name delimited by whitespace or the tag start.
bool FindTagAttribute(std::string_view tag, std::string_view name, std::string_view& outValue) {
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    std::size_t from = 0;
    while (true) {
        const std::size_t pos = tag.find(name, from);
        if (pos == std::string_view::npos) return false;
        from = pos + name.size();
        if (pos > 0 && !isSpace(tag[pos - 1]) && tag[pos - 1] != '<') continue;
        std::size_t cursor = pos + name.size();
        while (cursor < tag.size() && isSpace(tag[cursor])) ++cursor;
        if (cursor >= tag.size() || tag[cursor] != '=') continue;
        ++cursor;
        while (cursor < tag.size() && isSpace(tag[cursor])) ++cursor;
        if (cursor >= tag.size() || (tag[cursor] != '"' && tag[cursor] != '\'')) continue;
        const char quote = tag[cursor];
        const std::size_t valueStart = ++cursor;
        const std::size_t valueEnd = tag.find(quote, valueStart);
        if (valueEnd == std::string_view::npos) return false;
        outValue = tag.substr(valueStart, valueEnd - valueStart);
        return true;
    }
}

// 解码 XML 预定义实体，保证带转义的属性值也能参与语言查找。
// Decode the predefined XML entities so escaped attribute values still participate in language lookup.
std::string DecodeXmlEntities(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '&') {
            const std::size_t semi = text.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 6) {
                const std::string_view entity = text.substr(i + 1, semi - i - 1);
                const char decoded = entity == "amp" ? '&' : entity == "lt" ? '<' : entity == "gt" ? '>' :
                    entity == "quot" ? '"' : entity == "apos" ? '\'' : '\0';
                if (decoded) { out += decoded; i = semi; continue; }
            }
        }
        out += text[i];
    }
    return out;
}

// 从游戏 user_engine_option_save.xml 中解析 _textLanguage 属性值（若不存在或未识别则返回空串）
// Parse the _textLanguage attribute value from the game's user_engine_option_save.xml (returns empty if missing/unrecognized)
std::string I18nManager::ParseGameLanguageFromOptionXml(std::string_view xmlText) {
    // 先定位包含 _textLanguage 的完整标签，再与属性顺序无关地提取 Name 与 _value，单双引号均支持。
    // Locate the full tag containing _textLanguage first, then extract Name and _value regardless of attribute order, supporting both quote styles.
    std::size_t searchFrom = 0;
    while (true) {
        const std::size_t keyPos = xmlText.find("_textLanguage", searchFrom);
        if (keyPos == std::string_view::npos) return {};
        searchFrom = keyPos + 1;
        const std::size_t tagStart = xmlText.rfind('<', keyPos);
        if (tagStart == std::string_view::npos) continue;
        std::size_t tagEnd = xmlText.find('>', keyPos);
        if (tagEnd == std::string_view::npos) tagEnd = xmlText.size() - 1;
        const std::string_view tag = xmlText.substr(tagStart, tagEnd - tagStart + 1);
        std::string_view name, value;
        if (!FindTagAttribute(tag, "Name", name) || name != "_textLanguage") continue;
        if (!FindTagAttribute(tag, "_value", value)) return {};
        const int idx = FindLanguageOptionIndex(DecodeXmlEntities(value));
        return (idx > 0) ? std::string(kSupportedLanguages[static_cast<std::size_t>(idx)].code) : std::string();
    }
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
        // 语言检测只读取有界大小的文件，异常超大文件直接走现有语言回退，避免检测线程过量分配内存。
        // Language detection only reads files within a bounded size; abnormally large files go straight to the existing language fallback instead of allocating excessively on the detection thread.
        constexpr std::uintmax_t kMaxOptionXmlBytes = 1024 * 1024;
        std::error_code ec;
        const std::uintmax_t size = std::filesystem::file_size(xmlPath, ec);
        if (!ec && size <= kMaxOptionXmlBytes) {
            std::ifstream ifs(xmlPath, std::ios::binary);
            if (ifs) {
                std::string buffer(static_cast<std::size_t>(size), '\0');
                ifs.read(buffer.data(), static_cast<std::streamsize>(size));
                // 流读取失败单独检查，失败时同样回退而不是解析不完整内容。
                // Stream read failures are checked separately and also fall back instead of parsing incomplete content.
                if (ifs.gcount() == static_cast<std::streamsize>(size)) {
                    const std::string xmlLang = ParseGameLanguageFromOptionXml(buffer);
                    if (!xmlLang.empty()) return xmlLang;
                }
            }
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
