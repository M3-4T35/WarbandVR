#include "xr/mapping_view.h"

#include <algorithm>

namespace xr {
namespace {

using bindings::Function;
using bindings::Layer;
using Style = MappingView::Item::Style;

constexpr int kMargin = 30;
constexpr int kInner = MappingView::kWidth - 2 * kMargin;
constexpr int kListTop = 146, kRow = 64, kCellH = 56;
constexpr int kLabelW = 370, kGap = 12, kCellW = (kInner - kLabelW - 2 * kGap) / 2;
constexpr int kInfoY = 926, kStatusY = 1016, kButtonY = 1090, kButtonH = 66;
constexpr int kColumns = 3, kFilesPerPage = 10;

constexpr COLORREF kBackground = RGB(24, 26, 31), kPanel = RGB(48, 53, 63), kLine = RGB(74, 81, 95),
                   kHover = RGB(70, 110, 170), kAccent = RGB(43, 84, 150), kText = RGB(236, 238, 242),
                   kDim = RGB(165, 172, 183), kOff = RGB(96, 103, 116), kChangedText = RGB(255, 205, 110);

std::wstring FromAnsi(const std::string& s)
{
    const int n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1)
        MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, w.data(), n);
    return w;
}

} // namespace

void MappingView::Configure(bindings::Family family, config::Lang lang, const std::string& settingsPath)
{
    if (family != family_)
        page_ = Page::List; // autre manette : la commande en cours de choix n'existe peut-être plus
    family_ = family;
    lang_ = lang;
    settings_ = settingsPath;
}

void MappingView::Add(int x, int y, int w, int h, std::wstring text, Style style, Action action, int arg)
{
    items_.push_back({RECT{x, y, x + w, y + h}, std::move(text), style, action, arg});
}

void MappingView::Build()
{
    items_.clear();
    Add(kMargin, 16, 560, 66, T(L"Controller buttons", L"Touches des manettes"), Style::Title);
    if (page_ == Page::Functions)
        BuildFunctions();
    else if (page_ == Page::Files)
        BuildFiles();
    else
        BuildList();
    Add(kMargin, kStatusY, kInner, 60, status_, Style::Status);
    if (page_ != Page::List) {
        Add(kMargin, kButtonY, 300, kButtonH, T(L"Back", L"Retour"), Style::Button, Action::Back);
        return;
    }
    const int w = (kInner - 3 * kGap) / 4;
    const auto button = [&](int i, const wchar_t* text, Action a, bool on = true) {
        Add(kMargin + i * (w + kGap), kButtonY, w, kButtonH, text, on ? Style::Button : Style::Disabled, on ? a : Action::None);
    };
    button(0, T(L"Reset to default", L"Tout par défaut"), Action::Reset);
    button(1, T(L"Export", L"Exporter"), Action::Export);
    button(2, T(L"Import", L"Importer"), Action::Import);
    button(3, T(L"Undo", L"Annuler"), Action::Undo, !undo_.empty());
}

void MappingView::BuildList()
{
    const int tabW = 270, tabX = kWidth - kMargin - 2 * tabW - kGap;
    Add(tabX, 18, tabW, 62, L"Combat", menus_ ? Style::Tab : Style::Active, Action::TabCombat);
    Add(tabX + tabW + kGap, 18, tabW, 62, T(L"Menus and map", L"Menus et carte"), menus_ ? Style::Active : Style::Tab,
        Action::TabMenus);

    const bindings::Map map = bindings::Effective(family_);
    const int first = kMargin + kLabelW + kGap, second = first + kCellW + kGap;
    Add(kMargin, 100, kLabelW, 40, T(L"Button", L"Bouton"), Style::Heading);
    Add(first, 100, kCellW, 40, T(L"Press", L"Appui"), Style::Heading);
    if (!menus_)
        Add(second, 100, kCellW, 40, T(L"Long press", L"Appui long"), Style::Heading);

    const auto cell = [&](int x, int y, int w, int slot, bool locked) {
        const Function f = map.At(slot);
        const bool changed = f != bindings::DefaultOf(family_, slot);
        Add(x, y, w, kCellH, locked || f == Function::None ? L"—" : bindings::FunctionName(f, lang_),
            locked ? Style::Locked : changed ? Style::Changed : Style::Cell, locked ? Action::LockedCell : Action::Cell, slot);
    };
    int y = kListTop;
    for (int c = 0; c < bindings::kControls; ++c) {
        const auto control = static_cast<bindings::Control>(c);
        const int press = bindings::SlotIndex(menus_ ? Layer::Menu : Layer::Press, control);
        if (press < 0 || !bindings::HasControl(family_, control))
            continue;
        Add(kMargin, y, kLabelW, kCellH, bindings::ControlName(control, family_, lang_), Style::Label);
        cell(first, y, menus_ ? 2 * kCellW + kGap : kCellW, press, false);
        const int hold = menus_ ? -1 : bindings::SlotIndex(Layer::Hold, control);
        if (hold >= 0)
            cell(second, y, kCellW, hold, bindings::Continuous(map.press[c]));
        y += kRow;
    }
    const wchar_t* info =
        menus_ ? T(L"Always: trigger = click, stick up / down = scroll and zoom, stick left / right = turn the map. "
                   L"Menu button: Escape, held: recenter.",
                   L"Toujours : gâchette = clic, stick haut / bas = défiler et zoomer, stick gauche / droite = tourner la "
                   L"carte. Bouton menu : Échap, tenu : recentrer.")
               : T(L"Always: left stick = walk, right stick = turn. Menu button: Escape, held: recenter. In yellow: changed "
                   L"from the default.",
                   L"Toujours : stick gauche = marcher, stick droit = tourner. Bouton menu : Échap, tenu : recentrer. En "
                   L"jaune : différent du réglage par défaut.");
    Add(kMargin, kInfoY, kInner, 80, info, Style::Text);
}

void MappingView::BuildFunctions()
{
    const bindings::Slot& s = bindings::Slots()[slot_];
    const wchar_t* layer = s.layer == Layer::Press  ? T(L"press", L"appui")
                           : s.layer == Layer::Hold ? T(L"long press", L"appui long")
                                                    : T(L"menus and map", L"menus et carte");
    Add(kMargin, 92, kInner, 48,
        bindings::ControlName(s.control, family_, lang_) + L" (" + layer + L") : " +
            T(L"which command?", L"quelle commande ?"),
        Style::Heading);
    const Function chosen = bindings::Get(slot_), standard = bindings::DefaultOf(family_, slot_);
    const int w = (kInner - (kColumns - 1) * kGap) / kColumns, h = 74;
    int n = 0;
    for (int i = 0; i < bindings::kFunctions; ++i) {
        const auto f = static_cast<Function>(i);
        if (!bindings::Allowed(f, s.layer))
            continue;
        std::wstring text = bindings::FunctionName(f, lang_);
        if (f == Function::Default)
            text += std::wstring(L" : ") + bindings::FunctionName(standard, lang_);
        Add(kMargin + n % kColumns * (w + kGap), kListTop + n / kColumns * (h + 8), w, h, text,
            f == chosen ? Style::Active : Style::Button, Action::Choose, i);
        ++n;
    }
}

void MappingView::BuildFiles()
{
    Add(kMargin, 92, kInner, 48, T(L"Which shared mapping?", L"Quelles touches partagées ?"), Style::Heading);
    const int first = filePage_ * kFilesPerPage, count = static_cast<int>(files_.size());
    for (int i = first; i < std::min(count, first + kFilesPerPage); ++i)
        Add(kMargin, kListTop + (i - first) * 74, kInner, 66, FromAnsi(files_[i]), Style::Button, Action::File, i);
    if (count == 0)
        Add(kMargin, kListTop, kInner, 80, T(L"No file yet.", L"Aucun fichier pour l'instant."), Style::Text);
    if (count > kFilesPerPage)
        Add(kWidth - kMargin - 300, kButtonY, 300, kButtonH, T(L"Next page", L"Page suivante"), Style::Button,
            Action::NextPage);
    Add(kMargin, kInfoY, kInner, 80,
        std::wstring(T(L"Files received from other players go in this folder: ",
                       L"Les fichiers reçus d'autres joueurs se mettent dans ce dossier : ")) +
            FromAnsi(bindings::ShareDir(settings_)),
        Style::Text);
}

void MappingView::Snapshot()
{
    undo_.clear();
    for (int i = 0; i < static_cast<int>(bindings::Slots().size()); ++i)
        undo_.push_back(bindings::Get(i));
}

bool MappingView::Save()
{
    changed_ = true;
    if (bindings::SaveChoices(settings_))
        return true;
    status_ = T(L"Applied, but warband_vr.ini could not be written: lost when the game closes.",
                L"Appliqué, mais warband_vr.ini n'a pas pu être écrit : perdu à la fermeture du jeu.");
    return false;
}

void MappingView::Apply(int slot, Function f)
{
    if (f == bindings::Get(slot))
        return;
    const std::vector<Function> before = undo_;
    Snapshot();
    const bool already = bindings::Effective(family_).escapeForced;
    bindings::Set(slot, f);
    if (!already && bindings::Effective(family_).escapeForced) {
        bindings::Set(slot, undo_[slot]);
        undo_ = before;
        status_ = T(L"Kept: this is the last button with Escape, which opens this panel. Give Escape to another button first.",
                    L"Gardé : c'est le dernier bouton avec Échap, qui ouvre ce panneau. Donnez d'abord Échap à un autre bouton.");
        return;
    }
    const bindings::Slot& s = bindings::Slots()[slot];
    if (Save())
        status_ = bindings::ControlName(s.control, family_, lang_) + L" : " +
                  bindings::FunctionName(bindings::Effective(family_).At(slot), lang_) + T(L". Saved.", L". Enregistré.");
}

void MappingView::Click(const Item& item)
{
    status_.clear();
    switch (item.action) {
    case Action::TabCombat:
    case Action::TabMenus:
        menus_ = item.action == Action::TabMenus;
        break;
    case Action::Cell:
        slot_ = item.arg;
        page_ = Page::Functions;
        break;
    case Action::LockedCell:
        status_ = T(L"The short command works as long as the button is held: no long press on this button.",
                    L"La commande de ce bouton agit tant qu'il est tenu : pas d'appui long possible.");
        break;
    case Action::Choose:
        page_ = Page::List;
        Apply(slot_, static_cast<Function>(item.arg));
        break;
    case Action::Back:
        page_ = Page::List;
        break;
    case Action::Reset:
        Snapshot();
        bindings::ResetAll();
        if (Save())
            status_ = T(L"Default buttons restored (Undo brings yours back).",
                        L"Touches par défaut remises (Annuler rend les vôtres).");
        break;
    case Action::Undo: {
        const std::vector<Function> old = undo_;
        Snapshot(); // annuler l'annulation
        for (size_t i = 0; i < old.size(); ++i)
            bindings::Set(static_cast<int>(i), old[i]);
        if (Save())
            status_ = T(L"Previous buttons restored.", L"Touches précédentes remises.");
        break;
    }
    case Action::Export: {
        SYSTEMTIME t;
        GetLocalTime(&t);
        char name[64];
        sprintf_s(name, "\\touches_%04d-%02d-%02d_%02dh%02dm%02d.ini", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        const std::string path = bindings::ShareDir(settings_) + name;
        CreateDirectoryA(bindings::ShareDir(settings_).c_str(), nullptr);
        status_ = bindings::Export(path) ? std::wstring(T(L"File to share: ", L"Fichier à partager : ")) + FromAnsi(path)
                                         : std::wstring(T(L"Cannot write ", L"Écriture impossible : ")) + FromAnsi(path);
        break;
    }
    case Action::Import:
        files_ = bindings::SharedFiles(settings_);
        filePage_ = 0;
        page_ = Page::Files;
        break;
    case Action::NextPage:
        filePage_ = (filePage_ + 1) * kFilesPerPage < static_cast<int>(files_.size()) ? filePage_ + 1 : 0;
        break;
    case Action::File: {
        const std::string name = files_[item.arg];
        const std::vector<Function> before = undo_;
        Snapshot();
        if (!bindings::Import(bindings::ShareDir(settings_) + "\\" + name)) {
            undo_ = before;
            status_ = T(L"This file has no controller buttons.", L"Ce fichier ne contient pas de touches de manettes.");
            break;
        }
        page_ = Page::List;
        if (Save())
            status_ = std::wstring(T(L"Imported (Undo brings yours back): ", L"Importé (Annuler rend les vôtres) : ")) +
                      FromAnsi(name);
        break;
    }
    default:
        break;
    }
}

bool MappingView::Update(bool hover, float u, float v, bool click)
{
    Build();
    const POINT p{static_cast<LONG>(u * kWidth), static_cast<LONG>(v * kHeight)};
    const auto at = [&] {
        for (size_t i = 0; hover && i < items_.size(); ++i)
            if (items_[i].action != Action::None && PtInRect(&items_[i].rect, p))
                return static_cast<int>(i);
        return -1;
    };
    hover_ = at();
    if (click && hover_ >= 0) {
        const Item item = items_[hover_];
        Click(item);
        Build();
        hover_ = at();
    }
    std::wstring key = std::to_wstring(hover_);
    for (const Item& i : items_)
        key += L"|" + std::to_wstring(static_cast<int>(i.style)) + i.text;
    if (key == drawnKey_)
        return false;
    drawnKey_ = std::move(key);
    return true;
}

void MappingView::Close()
{
    page_ = Page::List;
    status_.clear();
    hover_ = -1;
}

bool MappingView::TakeChanged()
{
    const bool c = changed_;
    changed_ = false;
    return c;
}

void MappingView::Draw(HDC dc)
{
    const auto font = [](int size, int weight) {
        return CreateFontW(-size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    };
    HFONT title = font(44, FW_BOLD), bold = font(31, FW_SEMIBOLD), body = font(30, FW_NORMAL), small = font(26, FW_NORMAL);
    HGDIOBJ oldFont = SelectObject(dc, body), oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
    SetBkMode(dc, TRANSPARENT);
    const RECT all{0, 0, kWidth, kHeight};
    HBRUSH background = CreateSolidBrush(kBackground);
    FillRect(dc, &all, background);
    DeleteObject(background);

    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& item = items_[i];
        const bool box = item.style >= Style::Cell;
        if (box) {
            const bool on = static_cast<int>(i) == hover_ && item.style != Style::Locked;
            HBRUSH b = CreateSolidBrush(on                              ? kHover
                                        : item.style == Style::Active   ? kAccent
                                        : item.style == Style::Locked || item.style == Style::Disabled ? kBackground
                                                                                                       : kPanel);
            HPEN pen = CreatePen(PS_SOLID, 2, kLine);
            HGDIOBJ oldBrush = SelectObject(dc, b), previous = SelectObject(dc, pen);
            RoundRect(dc, item.rect.left, item.rect.top, item.rect.right, item.rect.bottom, 16, 16);
            SelectObject(dc, oldBrush);
            SelectObject(dc, previous);
            DeleteObject(b);
            DeleteObject(pen);
        }
        const bool wraps = item.style == Style::Text || item.style == Style::Status || item.action == Action::Choose;
        const COLORREF color = item.style == Style::Changed || item.style == Style::Status ? kChangedText
                               : item.style == Style::Locked || item.style == Style::Disabled ? kOff
                               : item.style == Style::Heading || item.style == Style::Text    ? kDim
                                                                                              : kText;
        SetTextColor(dc, color);
        SelectObject(dc, item.style == Style::Title                                   ? title
                         : item.style == Style::Label || item.style == Style::Button ? bold
                         : wraps                                                      ? small
                                                                                      : body);
        if (item.action == Action::Choose)
            SelectObject(dc, small);
        RECT r = item.rect;
        if (box)
            InflateRect(&r, -12, -2);
        const UINT align = item.style >= Style::Button ? DT_CENTER : DT_LEFT;
        if (wraps) {
            RECT measure = r;
            DrawTextW(dc, item.text.c_str(), -1, &measure, align | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
            if (box) // centré en hauteur
                r.top += std::max(0L, (r.bottom - r.top - (measure.bottom - measure.top)) / 2);
            DrawTextW(dc, item.text.c_str(), -1, &r, align | DT_WORDBREAK | DT_NOPREFIX);
        } else {
            DrawTextW(dc, item.text.c_str(), -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        }
    }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldPen);
    for (HFONT f : {title, bold, body, small})
        DeleteObject(f);
}

} // namespace xr
