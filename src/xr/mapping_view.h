#pragma once
// Panneau des touches des manettes : contenu, clics et dessin GDI, sans rien d'OpenXR (essayé hors jeu par
// tests/unit_tests). Le calque affiché à droite du menu Échap est dans xr_mapping.
#include "util/bindings.h"

#include <windows.h>

#include <string>
#include <vector>

namespace xr {

class MappingView {
public:
    static constexpr int kWidth = 1280, kHeight = 1180;

    // settingsPath : warband_vr.ini, où les choix sont enregistrés aussitôt
    void Configure(bindings::Family family, config::Lang lang, const std::string& settingsPath);
    // Pointeur en (u, v) normalisés (v vers le bas) ; click : nouvel appui. true : à redessiner.
    bool Update(bool hover, float u, float v, bool click);
    void Draw(HDC dc);
    void Close(); // panneau caché : retour à la liste la prochaine fois
    bool TakeChanged(); // affectation modifiée depuis le dernier appel

    enum class Action { None, TabCombat, TabMenus, Cell, LockedCell, Choose, Back, Reset, Export, Import, File, NextPage, Undo };
    struct Item {
        enum class Style { Title, Heading, Label, Text, Status, Cell, Changed, Locked, Button, Disabled, Tab, Active };
        RECT rect;
        std::wstring text;
        Style style;
        Action action = Action::None;
        int arg = 0;
    };
    const std::vector<Item>& Items() const { return items_; }

private:
    enum class Page { List, Functions, Files };
    void Build();
    void BuildList();
    void BuildFunctions();
    void BuildFiles();
    void Click(const Item& item);
    void Apply(int slot, bindings::Function f);
    void Snapshot();
    bool Save();
    const wchar_t* T(const wchar_t* en, const wchar_t* fr) const { return lang_ == config::Lang::French ? fr : en; }
    void Add(int x, int y, int w, int h, std::wstring text, Item::Style style, Action action = Action::None, int arg = 0);

    bindings::Family family_ = bindings::Family::Touch;
    config::Lang lang_ = config::Lang::English;
    std::string settings_;
    Page page_ = Page::List;
    bool menus_ = false; // onglet « menus et carte »
    int slot_ = 0;       // commande en cours de choix
    int filePage_ = 0;
    std::vector<std::string> files_;
    std::vector<bindings::Function> undo_;
    std::wstring status_;
    bool changed_ = false;
    std::vector<Item> items_;
    int hover_ = -1;
    std::wstring drawnKey_;
};

} // namespace xr
