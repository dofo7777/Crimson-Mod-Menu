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
    // 关于页 Logo 拼图的标题、状态与各类输入提示。
    // Titles, status, and input hints for the About page logo puzzle.
    {
        "cmm_puzzle_title",
        {
            "Logo puzzle", "Logo 拼图", "Logo 拼圖", "로고 퍼즐", "ロゴパズル",
            "Logo-Puzzle", "Puzzle du logo", "Rompecabezas del logotipo", "Rompecabezas del logotipo", "Quebra-cabeça do logotipo",
            "Пазл с логотипом", "Puzzle del logo", "Puzzle z logo", "Logo bulmacası", "لغز الشعار"
        }
    },
    {
        "cmm_puzzle_moves",
        {
            "Moves: {}", "步数：{}", "步數：{}", "이동 횟수: {}", "手数：{}",
            "Züge: {}", "Coups : {}", "Movimientos: {}", "Movimientos: {}", "Movimentos: {}",
            "Ходы: {}", "Mosse: {}", "Ruchy: {}", "Hamle: {}", "عدد الحركات: {}"
        }
    },
    {
        "cmm_puzzle_ready",
        {
            "Select the logo to play.",
            "选择 Logo 开始拼图。",
            "選擇 Logo 開始拼圖。",
            "로고를 선택하여 퍼즐을 시작하세요.",
            "ロゴを選択するとパズルが始まります。",
            "Wähle das Logo, um das Puzzle zu starten.",
            "Sélectionnez le logo pour commencer le puzzle.",
            "Selecciona el logotipo para empezar el rompecabezas.",
            "Selecciona el logotipo para empezar el rompecabezas.",
            "Selecione o logotipo para começar o quebra-cabeça.",
            "Выберите логотип, чтобы начать собирать пазл.",
            "Seleziona il logo per iniziare il puzzle.",
            "Wybierz logo, aby rozpocząć układanie.",
            "Bulmacayı başlatmak için logoyu seçin.",
            "اختر الشعار لبدء اللغز."
        }
    },
    {
        "cmm_puzzle_mouse",
        {
            "Click two tiles to swap them.",
            "依次点击两块图案即可交换。",
            "依次點選兩塊圖案即可交換。",
            "두 조각을 차례로 클릭하면 서로 자리가 바뀝니다.",
            "2つのピースを順にクリックすると入れ替わります。",
            "Klicke nacheinander auf zwei Teile, um sie zu tauschen.",
            "Cliquez sur deux pièces pour les échanger.",
            "Haz clic en dos piezas para intercambiarlas.",
            "Haz clic en dos piezas para intercambiarlas.",
            "Clique em duas peças para trocá-las de lugar.",
            "Нажмите на два фрагмента, чтобы поменять их местами.",
            "Fai clic su due tessere per scambiarle.",
            "Kliknij dwa elementy, aby zamienić je miejscami.",
            "İki parçaya sırayla tıklayarak yerlerini değiştirin.",
            "انقر على قطعتين لتبديل موضعيهما."
        }
    },
    {
        "cmm_puzzle_keyboard",
        {
            "Arrow keys: choose a tile. Enter: select. Esc: stop playing.",
            "方向键选择图块，回车选中，Esc 退出拼图。",
            "方向鍵選擇圖塊，Enter 選取，Esc 退出拼圖。",
            "방향키로 조각을 고르고 Enter로 선택하세요. Esc를 누르면 퍼즐에서 나갑니다.",
            "矢印キーでピースを選び、Enterで決定します。Escでパズルを終了します。",
            "Pfeiltasten: Teil wählen. Enter: auswählen. Esc: Puzzle verlassen.",
            "Flèches : choisir une pièce. Entrée : sélectionner. Échap : quitter le puzzle.",
            "Flechas: elegir una pieza. Intro: seleccionar. Esc: salir del rompecabezas.",
            "Flechas: elegir una pieza. Enter: seleccionar. Esc: salir del rompecabezas.",
            "Setas: escolher uma peça. Enter: selecionar. Esc: sair do quebra-cabeça.",
            "Стрелки: выбрать фрагмент. Enter: подтвердить. Esc: выйти из пазла.",
            "Frecce: scegli una tessera. Invio: seleziona. Esc: esci dal puzzle.",
            "Strzałki: wybierz element. Enter: zaznacz. Esc: wyjdź z układanki.",
            "Ok tuşları: parça seç. Enter: onayla. Esc: bulmacadan çık.",
            "مفاتيح الأسهم: اختيار قطعة. Enter: تحديد. Esc: الخروج من اللغز."
        }
    },
    {
        "cmm_puzzle_gamepad",
        {
            "Direction buttons: choose a tile. Confirm: select. Back: stop playing.",
            "方向键选择图块，确认键选中，返回键退出拼图。",
            "方向鍵選擇圖塊，確認鍵選取，返回鍵退出拼圖。",
            "방향 버튼으로 조각을 고르고 확인 버튼으로 선택하세요. 뒤로 버튼을 누르면 퍼즐에서 나갑니다.",
            "方向ボタンでピースを選び、決定ボタンで選択します。戻るボタンでパズルを終了します。",
            "Richtungstasten: Teil wählen. Bestätigen: auswählen. Zurück: Puzzle verlassen.",
            "Touches directionnelles : choisir une pièce. Confirmer : sélectionner. Retour : quitter le puzzle.",
            "Botones de dirección: elegir una pieza. Confirmar: seleccionar. Atrás: salir del rompecabezas.",
            "Botones de dirección: elegir una pieza. Confirmar: seleccionar. Atrás: salir del rompecabezas.",
            "Botões direcionais: escolher uma peça. Confirmar: selecionar. Voltar: sair do quebra-cabeça.",
            "Кнопки направления: выбрать фрагмент. Подтверждение: выбрать. Назад: выйти из пазла.",
            "Tasti direzionali: scegli una tessera. Conferma: seleziona. Indietro: esci dal puzzle.",
            "Przyciski kierunkowe: wybierz element. Potwierdź: zaznacz. Wstecz: wyjdź z układanki.",
            "Yön tuşları: parça seç. Onayla: seçimi onayla. Geri: bulmacadan çık.",
            "أزرار الاتجاهات: اختيار قطعة. تأكيد: تحديد. رجوع: الخروج من اللغز."
        }
    },
    {
        "cmm_puzzle_solved",
        {
            "Logo restored!", "Logo 已还原！", "Logo 已還原！", "로고 완성!", "ロゴが完成しました！",
            "Logo wiederhergestellt!", "Logo reconstitué !", "¡Logotipo restaurado!", "¡Logotipo restaurado!", "Logotipo restaurado!",
            "Логотип собран!", "Logo ricomposto!", "Logo ułożone!", "Logo tamamlandı!", "اكتمل الشعار!"
        }
    },
    {
        "cmm_puzzle_shuffle",
        {
            "Shuffle", "打乱", "打亂", "섞기", "シャッフル",
            "Mischen", "Mélanger", "Mezclar", "Mezclar", "Embaralhar",
            "Перемешать", "Mescola", "Wymieszaj", "Karıştır", "خلط"
        }
    },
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
