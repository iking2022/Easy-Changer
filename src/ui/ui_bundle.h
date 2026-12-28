#pragma once

#include <string>

namespace UiBundle {

inline constexpr const char kScriptPart1[] = R"SKINMOD_JS(
(function (rootScope) {
    "use strict";

    var root = $.GetContextPanel();
    if (!root || (root.IsValid && !root.IsValid())) {
        return;
    }

    function isValid(panel) {
        try {
            return !!panel && (!panel.IsValid || panel.IsValid());
        } catch (e) {
            return false;
        }
    }

    var isHudRoot = (root.id === "CitadelHudRoot");
    var rootPanelId = isHudRoot ? "SkinModHudRoot" : "SkinModDashRoot";

    var existing = null;
    try {
        if (root.FindChildTraverse) {
            existing = root.FindChildTraverse(rootPanelId);
        }
    } catch (e0) {
        existing = null;
    }

    if (root.__skinmod_installed && isValid(existing)) {
        return;
    }

    if (isValid(existing)) {
        try {
            existing.visible = false;
            if (existing.DeleteAsync) {
                existing.DeleteAsync(0);
            }
        } catch (e1) {}
    }

    if (typeof rootScope.window === "undefined") {
        try {
            rootScope.window = rootScope;
        } catch (e2) {}
    }

    var PAL = {
        backdrop: "#040c09df", bg: "#08120e", bar: "#121f19", card: "#14211b",
        hover: "#253c30", border: "#2a3831", muted: "#9eb0a8", text: "#f3f8f5",
        accent: "#19ce84", accentHover: "#52e7a5", chosen: "#103627",
        dim: "#799087", danger: "#ff938c", clear: "#00000000"
    };
    var ICON = {
        logo: 42, heroes: 43, skies: 44, installed: 45, close: 46, search: 47,
        refresh: 48, asc: 49, desc: 50, tick: 51, remove: 52, back: 53
    };
    // Match the supplied portrait atlas by GameBanana category, independent of sort order.
    var portraitIds = [
        33306, 42673, 49632, 33307, 41491, 41649, 42672, 49630, 40060, 41492,
        33308, 42674, 33310, 33311, 36472, 33312, 33313, 33314, 33315, 33316,
        33317, 41313, 33318, 33319, 49633, 39672, 33320, 33321, 49629, 42675,
        33322, 33323, 42671, 36529, 49634, 42676, 39980, 33324, 49631, 33325, 33330, 33326
    ];
    var portraitColors = [
        "699eff", "e77150", "fc887c", "f89550", "ffc75e", "c795eb", "b092ff", "ff9c43",
        "ef985a", "df5959", "89aeed", "d8cdff", "71d4d8", "f3b544", "ffa85a", "fc5648",
        "e9aa81", "70dbeb", "96ebb6", "e19453", "fa5f5f", "ba82ec", "cf7bd5", "d4ae7f",
        "ca585d", "ffd571", "f54270", "f9b851", "e87664", "748bff", "f9ba47", "ff643b",
        "f7aaa6", "9f89fc", "cca089", "ee8d7b", "8971ad", "8895ff", "fd5b40", "7cfa48",
        "cee54d", "84afff"
    ];
    var FILL = "fill-parent-flow(1.0)";
    var LINE = "1px solid " + PAL.border;
    var FONT = "Arial";

    var state = {
        open: false,
        openedEscapeMenu: false,
        openGraceUntil: 0,
        heroesRefreshedOnce: false,
        tab: "heroes",
        serverRegion: "",
        serverDraft: "",
        activeHeroId: 0,
        listOrder: 0,
        sortMode: 0,
        selectedModId: 0,
        selectedFileId: 0,
        selectedVariantIdx: 0,
        screenshotIdx: 0,
        fileDropdownOpen: false,
        variantDropdownOpen: false,
        installedVariantByKey: {},
        installedDropdownKey: "",
        confirmCache: false,
        showCleanup: false,
        searchGeneration: 0,
        suppressSearchChange: false,
        snap: null,
        keys: {
            heroes: "",
            mods: "",
            detail: "",
            skies: "",
            servers: "",
            installed: ""
        }
    };

    function hasClass(panel, cls) {
        if (!isValid(panel)) return false;
        try {
            if (panel.BHasClass && panel.BHasClass(cls)) return true;
        } catch (e) {}
        try {
            if (panel.HasClass && panel.HasClass(cls)) return true;
        } catch (e2) {}
        return false;
    }

    function sendRpc(envelope) {
        try {
            $.Msg("__SKINMOD_RPC__" + JSON.stringify(envelope));
        } catch (e) {}
    }

    function vkName(vk) {
        if (!vk || vk === 117) return "F6";
        if (vk >= 112 && vk <= 123) return "F" + String(vk - 111);
        if (vk >= 65 && vk <= 90) return String.fromCharCode(vk);
        if (vk >= 48 && vk <= 57) return String.fromCharCode(vk);
        return "VK " + String(vk);
    }

    function formatCount(n) {
        var v = Number(n) || 0;
        if (v >= 1000000) return (v / 1000000).toFixed(1) + "M";
        if (v >= 1000) return (v / 1000).toFixed(1) + "k";
        return String(v);
    }

    function formatBytes(bytes) {
        var b = Number(bytes) || 0;
        if (b <= 0) return "";
        if (b >= 1048576) return (b / 1048576).toFixed(1) + " МБ";
        if (b >= 1024) return (b / 1024).toFixed(0) + " КБ";
        return String(b) + " Б";
    }

    function initials(name) {
        if (!name || typeof name !== "string") return "?";
        var parts = name.trim().split(/\s+/);
        if (parts.length >= 2) {
            return (parts[0].charAt(0) + parts[1].charAt(0)).toUpperCase();
        }
        return name.trim().slice(0, 2).toUpperCase();
    }

    function isEscapeMenuOpen() {
        if (hasClass(root, "ShowEscapeMenu") || hasClass(root, "InEscapeMenu")) {
            return true;
        }
        try {
            if (root.FindChildTraverse) {
                var hud = root.FindChildTraverse("Hud");
                if (hasClass(hud, "ShowEscapeMenu") || hasClass(hud, "InEscapeMenu")) {
                    return true;
                }
                var esc = root.FindChildTraverse("EscapeMenu");
                if (hasClass(esc, "ShowEscapeMenu") || hasClass(esc, "Visible")) {
                    return true;
                }
            }
        } catch (e) {}
        return false;
    }

    function toCssProp(k) {
        return String(k).replace(/([A-Z])/g, "-$1").toLowerCase();
    }

    function setStyle(panel, key, val) {
        if (!panel || !panel.style) return;
        var cssKey = toCssProp(key);
        try { panel.style[cssKey] = val; } catch (e0) {}
        if (cssKey !== key) {
            try { panel.style[key] = val; } catch (e1) {}
        }
    }

    function applyStyles(panel, styles) {
        if (!panel || !styles) return;
        for (var k in styles) {
            if (Object.prototype.hasOwnProperty.call(styles, k)) {
                setStyle(panel, k, styles[k]);
            }
        }
    }

    function styleButtonHover(btn, baseBg, hoverBg) {
        if (typeof baseBg !== "undefined") btn.__baseBg = baseBg;
        if (typeof hoverBg !== "undefined") btn.__hoverBg = hoverBg;
        btn.SetPanelEvent("onmouseover", function () {
            if (!btn.__disabled) setStyle(btn, "backgroundColor", btn.__hoverBg);
        });
        btn.SetPanelEvent("onmouseout", function () {
            if (!btn.__disabled) setStyle(btn, "backgroundColor", btn.__baseBg);
        });
    }

    function makePanel(parent, id, styles) {
        var p = $.CreatePanel("Panel", parent, id || "");
        applyStyles(p, styles);
        return p;
    }

    function makeLabel(parent, id, text, styles) {
        var l = $.CreatePanel("Label", parent, id || "");
        l.html = false;
        l.text = text || "";
        l.hittest = false;
        setStyle(l, "fontFamily", FONT);
        applyStyles(l, styles);
        return l;
    }

    function spacer(parent) {
        makePanel(parent, "", { width: FILL, height: "1px" });
    }

    function tileUri(index) {
        return "s2r://panorama/images/easychanger/tile_" + index + ".vtex";
    }

    function setIconTile(img, index) {
        if (img.__tile === index) return;
        img.__tile = index;
        img.visible = true;
        try { img.SetImage(tileUri(index)); } catch (e) { img.visible = false; }
    }

    function icon(parent, index, size, color, fallback) {
        if (fallback) {
            parent = makePanel(parent, "", { width: size, height: size, verticalAlign: "center" });
            parent.hittest = false;
        }
        var img = $.CreatePanel("Image", parent, "");
        img.hittest = false;
        applyStyles(img, { width: size, height: size, verticalAlign: "center", washColor: color });
        if (fallback) {
            var label = makeLabel(parent, "", "", {
                fontSize: size, color: color, horizontalAlign: "center", verticalAlign: "center"
            });
            applyPreviewImage(img, label, tileUri(index), fallback, fallback);
            return parent;
        }
        setIconTile(img, index);
        return img;
    }

    function makeButton(parent, id, labelText, opts) {
        opts = opts || {};
        var btn = $.CreatePanel("Button", parent, id || "");
        btn.hittest = true;
        btn.__disabled = false;
        var fg = opts.fg || PAL.text;
        applyStyles(btn, {
            height: opts.height || "38px", verticalAlign: "center",
            backgroundColor: opts.bg || PAL.card, border: opts.border || LINE,
            borderRadius: "9px", padding: opts.padding || "0px 12px"
        });
        if (opts.width) setStyle(btn, "width", opts.width);
        if (opts.marginLeft) setStyle(btn, "marginLeft", opts.marginLeft);
        if (opts.marginRight) setStyle(btn, "marginRight", opts.marginRight);
        if (opts.marginBottom) setStyle(btn, "marginBottom", opts.marginBottom);
        var content = makePanel(btn, "", {
            horizontalAlign: "center", verticalAlign: "center", flowChildren: "right", maxWidth: "100%"
        });
        content.hittest = false;
        btn.__content = content;
        if (opts.network) btn.__signal = signalBars(content, 4, fg);
        if (opts.icon) {
            var fallback = labelText ? "" : opts.icon === ICON.close ? "×" : opts.icon === ICON.refresh ? "↻" : "←";
            btn.__icon = icon(content, opts.icon, "19px", fg, fallback);
            if (labelText) setStyle(btn.__icon, "marginRight", "8px");
        }
        btn.__label = makeLabel(content, "", labelText, {
            fontSize: "14px", fontWeight: "bold", color: fg, verticalAlign: "center",
            textOverflow: "ellipsis", whiteSpace: "nowrap", maxWidth: "100%"
        });
        btn.__label.visible = !!labelText;
        styleButtonHover(btn, opts.bg || PAL.card, opts.hoverBg || PAL.hover);
        btn.SetPanelEvent("onactivate", function () {
            if (!btn.__disabled && opts.onClick) opts.onClick();
        });
        return btn;
    }

    function setButtonEnabled(btn, enabled) {
        btn.__disabled = !enabled;
        btn.enabled = !!enabled;
        setStyle(btn, "opacity", enabled ? "1.0" : "0.42");
    }

    function badge(parent) {
        var box = makePanel(parent, "", {
            backgroundColor: "#ffffff17", borderRadius: "6px", height: "24px",
            minWidth: "32px", marginLeft: "11px", padding: "0px 8px", verticalAlign: "center"
        });
        return makeLabel(box, "", "0", {
            fontSize: "13px", color: PAL.muted, fontWeight: "bold",
            horizontalAlign: "center", verticalAlign: "center"
        });
    }

    function checkMark(parent) {
        var mark = makePanel(parent, "", {
            width: "17px", height: "17px", horizontalAlign: "right", marginTop: "5px",
            marginRight: "5px", backgroundColor: PAL.accent, borderRadius: "50%"
        });
        mark.hittest = false;
        setStyle(icon(mark, ICON.tick, "12px", PAL.bg), "horizontalAlign", "center");
    }

    function applyPreviewImage(img, phLabel, vtexUri, pendingText, errorText, backupUri) {
        function showPlaceholder(text) {
            if (!isValid(img) || !isValid(phLabel)) return;
            img.visible = false;
            phLabel.text = text || "";
            phLabel.visible = true;
        }
        if (!vtexUri || typeof vtexUri !== "string") {
            showPlaceholder(pendingText);
            return;
        }
        function onFailure() {
            if (!isValid(img)) return;
            if (backupUri && backupUri !== vtexUri) {
                var next = backupUri;
                backupUri = "";
                try { img.SetImage(next); return; } catch (e) {}
            }
            showPlaceholder(errorText || pendingText);
        }
        // SetImage can return before the texture loads.
        if ($.RegisterEventHandler) {
            try { $.RegisterEventHandler("ImageFailedLoad", img, onFailure); } catch (e) {}
        }
        img.visible = true;
        phLabel.visible = false;
        try { img.SetImage(vtexUri); } catch (e2) { onFailure(); }
    }

    function findHero(snap, heroId) {
        if (!snap || !snap.heroes) return null;
        for (var i = 0; i < snap.heroes.length; i++) {
            if (snap.heroes[i].id === heroId) return snap.heroes[i];
        }
        return null;
    }

    function findMod(snap, modId) {
        if (!snap || !snap.mods) return null;
        for (var i = 0; i < snap.mods.length; i++) {
            if (snap.mods[i].id === modId) return snap.mods[i];
        }
        return null;
    }

    function findDownload(snap, modId, fileId) {
        if (!snap || !snap.downloads) return null;
        for (var i = 0; i < snap.downloads.length; i++) {
            var d = snap.downloads[i];
            if (d.mod === modId && (!fileId || d.file === fileId)) {
                return d;
            }
        }
        return null;
    }

    function hasAnyDownloadForMod(snap, modId) {
        return !!findDownload(snap, modId, 0);
    }

    function clearChildren(panel) {
        if (!isValid(panel)) return;
        try {
            if (panel.RemoveAndDeleteChildren) {
                panel.RemoveAndDeleteChildren();
                return;
            }
        } catch (e) {}
        try {
            var n = panel.GetChildCount ? panel.GetChildCount() : 0;
            for (var i = n - 1; i >= 0; i--) {
                var ch = panel.GetChild(i);
                if (isValid(ch) && ch.DeleteAsync) ch.DeleteAsync(0);
            }
        } catch (e2) {}
    }

    function preview(parent, uri, pending, error, backup) {
        var img = $.CreatePanel("Image", parent, "");
        img.hittest = false;
        applyStyles(img, { width: "100%", height: "100%" });
        var fallback = makeLabel(parent, "", "", {
            color: PAL.muted, fontSize: "14px", horizontalAlign: "center", verticalAlign: "center"
        });
        applyPreviewImage(img, fallback, uri, pending, error, backup);
    }

    function portrait(parent, hero, size) {
        var box = makePanel(parent, "", { width: size, height: size, verticalAlign: "center" });
        var index = portraitIds.indexOf(hero.id);
        var uri = index >= 0 && state.snap.atlasReady ? tileUri(index) : hero.iconVtex;
        preview(box, uri, initials(hero.name), "", hero.iconVtex);
    }
)SKINMOD_JS";

inline constexpr const char kScriptPart2[] = R"SKINMOD_JS(
    // Build root skeleton (z-index above Deadlock ForegroundContainer/EscapeMenu/Party)
    var uiRoot = makePanel(root, rootPanelId, {
        width: "100%",
        height: "100%",
        zIndex: "9998"
    });
    uiRoot.hittest = false;

    var triggerBtn = makeButton(uiRoot, "SkinModTriggerBtn", "easychanger [F6]", {
        icon: ICON.logo, bg: PAL.bar, border: "1px solid #197953", fg: PAL.accent, onClick: onToggle
    });
    applyStyles(triggerBtn, {
        horizontalAlign: "right", verticalAlign: "top", marginTop: "62px",
        marginRight: "22px", zIndex: "9998"
    });
    triggerBtn.visible = !isHudRoot || isEscapeMenuOpen();

    // Modal overlay
    var overlay = makePanel(uiRoot, "SkinModOverlay", {
        width: "100%",
        height: "100%",
        zIndex: "9999"
    });
    overlay.visible = false;
    overlay.hittest = true;

    var backdrop = makePanel(overlay, "SkinModBackdrop", {
        width: "100%",
        height: "100%",
        backgroundColor: PAL.backdrop,
        zIndex: "0"
    });
    backdrop.hittest = true;

    var modal = makePanel(overlay, "SkinModModal", {
        width: "1320px", maxWidth: "96%",
        height: "858px", maxHeight: "94%",
        horizontalAlign: "center",
        verticalAlign: "center",
        backgroundColor: PAL.bg,
        border: LINE,
        borderRadius: "16px",
        overflow: "squish squish",
        flowChildren: "down",
        zIndex: "1"
    });
    modal.hittest = true;
    modal.acceptsinput = true;
    modal.acceptsfocus = true;

    function closeModal() {
        if (!state.open) return;
        state.confirmCache = state.showCleanup = false;
        state.open = false;
        ++state.searchGeneration;
        state.fileDropdownOpen = false;
        state.variantDropdownOpen = false;
        state.installedDropdownKey = "";
        overlay.visible = false;
        triggerBtn.visible = isHudRoot ? isEscapeMenuOpen() : true;
        if (isHudRoot && state.openedEscapeMenu) {
            state.openedEscapeMenu = false;
            $.Schedule(0.03, function () {
                if (!state.open && isEscapeMenuOpen()) {
                    try {
                        $.DispatchEvent("CitadelToggleEscapeMenu");
                    } catch (e) {}
                }
            });
        } else {
            state.openedEscapeMenu = false;
        }
        sendRpc({ cmd: "close" });
    }

    function backToHeroes() {
        ++state.searchGeneration;
        state.activeHeroId = 0;
        resetSelection();
        renderAll(true);
    }

    function cancel() {
        if (state.confirmCache) {
            state.confirmCache = false;
            renderAll(false);
            return;
        }
        if (state.tab === "heroes" && state.activeHeroId) backToHeroes();
        else closeModal();
    }

    backdrop.SetPanelEvent("onactivate", closeModal);
    backdrop.SetPanelEvent("onmouseactivate", closeModal);
    backdrop.SetPanelEvent("oncancel", cancel);
    overlay.SetPanelEvent("oncancel", cancel);
    modal.SetPanelEvent("oncancel", cancel);

    var header = makePanel(modal, "SkinModHeader", {
        width: "100%", height: "75px", flowChildren: "right",
        borderRadius: "15px 15px 0px 0px",
        backgroundColor: PAL.bar, borderBottom: LINE, padding: "0px 16px 0px 23px"
    });
    icon(header, ICON.logo, "34px", PAL.accent);
    makeLabel(header, "SkinModBrand", "easychanger", {
        color: PAL.text, fontSize: "21px", fontWeight: "bold", marginLeft: "10px", verticalAlign: "center"
    });
    makePanel(header, "", {
        width: "1px", height: "28px", marginLeft: "30px", marginRight: "17px",
        backgroundColor: PAL.border, verticalAlign: "center"
    });

    function setActiveTab(tab) {
        state.confirmCache = state.showCleanup = false;
        ++state.searchGeneration;
        if (state.tab !== tab) {
            state.listOrder = 0;
            listSearch.input.text = "";
        }
        state.tab = tab;
        if (tab === "servers") {
            state.serverDraft = "";
            state.serverRegion = "";
            sendRpc({ cmd: "refresh_servers" });
        }
        state.fileDropdownOpen = false;
        state.variantDropdownOpen = false;
        state.installedDropdownKey = "";
        if (tab === "heroes") {
            if (!state.heroesRefreshedOnce) {
                state.heroesRefreshedOnce = true;
                sendRpc({ cmd: "refresh_heroes" });
            }
            backToHeroes();
            return;
        }
        var skies = state.snap && state.snap.skies;
        if (tab === "skyboxes" && (!skies || (!skies.loading &&
            (!skies.items || !skies.items.length || !skies.items[0].previewVtex)))) {
            sendRpc({ cmd: "load_skies" });
        }
        renderAll(true);
    }

    function tabButton(key, id, label, tile) {
        var btn = makeButton(header, id, label, {
            icon: tile, network: key === "servers", height: "40px", padding: "0px 14px", marginRight: "4px",
            bg: PAL.clear, fg: PAL.muted, border: "1px solid transparent",
            onClick: function () { setActiveTab(key); }
        });
        btn.__tab = key;
        return btn;
    }
    var tabs = [
        tabButton("heroes", "SkinModTabHeroes", "Герои", ICON.heroes),
        tabButton("skyboxes", "SkinModTabSkies", "Скайбоксы", ICON.skies),
        tabButton("installed", "SkinModTabInstalled", "Установленные", ICON.installed),
        tabButton("servers", "SkinModTabServers", "Серверы")
    ];
    var installedCount = badge(tabs[2].__content);
    spacer(header);

    var enabledBtn = $.CreatePanel("Button", header, "SkinModEnabledBtn");
    applyStyles(enabledBtn, { height: "40px", flowChildren: "right", verticalAlign: "center" });
    var enabledLabel = makeLabel(enabledBtn, "", "Включено", {
        fontSize: "14px", fontWeight: "bold", color: PAL.text, verticalAlign: "center", marginRight: "18px"
    });
    var switchTrack = makePanel(enabledBtn, "", {
        width: "41px", height: "22px", borderRadius: "11px", padding: "3px",
        backgroundColor: PAL.accent, verticalAlign: "center"
    });
    var knob = makePanel(switchTrack, "", {
        width: "16px", height: "16px", backgroundColor: PAL.bg, borderRadius: "50%", horizontalAlign: "right"
    });
    enabledBtn.SetPanelEvent("onactivate", function () {
        sendRpc({ cmd: "set_enabled", enabled: state.snap ? !state.snap.enabled : false });
    });
    enabledBtn.SetPanelEvent("onmouseover", function () { setStyle(enabledLabel, "color", PAL.accent); });
    enabledBtn.SetPanelEvent("onmouseout", function () { setStyle(enabledLabel, "color", PAL.text); });
    makeButton(header, "SkinModCloseBtn", "", {
        icon: ICON.close, width: "38px", padding: "0px", marginLeft: "10px", bg: PAL.clear,
        border: "0px solid transparent", fg: PAL.muted, onClick: closeModal
    });

    var body = makePanel(modal, "SkinModBody", {
        width: "100%", height: FILL, padding: "0px 23px 20px 23px", flowChildren: "down"
    });
    var tools = makePanel(body, "", {
        width: "100%", height: "76px", flowChildren: "right"
    });
    var backBtn = makeButton(tools, "SkinModBackHeroesBtn", "", {
        icon: ICON.back, width: "38px", padding: "0px", marginRight: "12px", onClick: backToHeroes
    });
    var pageTitle = makeLabel(tools, "SkinModTitle", "Выбор героя", {
        color: PAL.text, fontSize: "21px", fontWeight: "bold", verticalAlign: "center",
        maxWidth: "240px", whiteSpace: "nowrap", textOverflow: "ellipsis"
    });
    var itemCount = badge(tools);
    spacer(tools);

    function searchField(id) {
        // A percentage max-width can collapse beside the fill-parent-flow spacer in Panorama.
        var box = makePanel(tools, id + "Box", {
            width: "300px", minWidth: "210px", height: "38px", backgroundColor: PAL.card, border: LINE,
            padding: "0px 9px", borderRadius: "9px", flowChildren: "right", verticalAlign: "center"
        });
        icon(box, ICON.search, "19px", PAL.muted);
        var field = makePanel(box, "", { width: FILL, height: "100%", marginLeft: "8px" });
        var hint = makeLabel(field, "", "", { fontSize: "14px", verticalAlign: "center", color: PAL.muted });
        var input = $.CreatePanel("TextEntry", field, id);
        applyStyles(input, {
            width: "100%", height: "100%", verticalAlign: "center", padding: "8px 0px 0px 0px",
            fontFamily: FONT, fontSize: "15px", color: PAL.text, backgroundColor: PAL.clear,
            border: "0px solid transparent"
        });
        input.SetPanelEvent("oncancel", cancel);
        try {
            input.SetPanelEvent("onfocus", function () { setStyle(box, "border", "1px solid " + PAL.accent); });
            input.SetPanelEvent("onblur", function () { setStyle(box, "border", LINE); });
        } catch (e) {}
        return { box: box, input: input, hint: hint };
    }

    var listSearch = searchField("SkinModHeroFilter");
    listSearch.input.SetPanelEvent("ontextentrychange", function () {
        listSearch.hint.visible = !listSearch.input.text;
        if (state.open) renderAll(false);
    });
    var listSort = makeButton(tools, "SkinModHeroSort", "Имя А–Я", {
        icon: ICON.asc, marginLeft: "10px", width: "150px", padding: "0px 6px",
        onClick: function () {
            state.listOrder = (state.listOrder + 1) % (state.tab === "heroes" ? 3 : 2);
            renderAll(false);
        }
    });
    var listRefresh = makeButton(tools, "SkinModRefreshHeroesBtn", "", {
        icon: ICON.refresh, width: "38px", padding: "0px", marginLeft: "10px",
        onClick: function () {
            sendRpc({ cmd: state.tab === "servers" ? "refresh_servers" :
                state.tab === "skyboxes" ? "load_skies" : "refresh_heroes" });
            renderAll(true);
        }
    });

    var catalogTools = makePanel(tools, "", { height: "100%", flowChildren: "right" });
    var prevPageBtn = makeButton(catalogTools, "SkinModPrevPageBtn", "", {
        icon: ICON.back, width: "38px", padding: "0px", onClick: function () { triggerBrowse(state.snap.page - 1); }
    });
    var pageLabel = makeLabel(catalogTools, "SkinModPageLabel", "", {
        color: PAL.muted, fontSize: "14px", marginLeft: "12px", marginRight: "12px", verticalAlign: "center"
    });
    var nextPageBtn = makeButton(catalogTools, "SkinModNextPageBtn", "", {
        icon: ICON.back, width: "38px", padding: "0px", onClick: function () { triggerBrowse(state.snap.page + 1); }
    });
    setStyle(nextPageBtn.__icon, "transform", "rotateZ(180deg)");
    var modSort = makeButton(catalogTools, "SkinModSort", "Популярные", {
        icon: ICON.desc, width: "158px", marginLeft: "10px", marginRight: "10px",
        onClick: function () {
            state.sortMode = (state.sortMode + 1) % 3;
            modSort.__label.text = ["Популярные", "Имя А–Я", "Новые"][state.sortMode];
            triggerBrowse(1);
        }
    });
    var modSearch = searchField("SkinModSearchInput");
    modSearch.hint.text = "Поиск скина";
    var modSearchInput = modSearch.input;
    var clearSearchBtn = makeButton(tools, "SkinModSearchClearBtn", "", {
        icon: ICON.close, width: "38px", padding: "0px", marginLeft: "8px",
        onClick: function () {
            clearModSearch();
            triggerBrowse(1);
        }
    });

    function clearModSearch() {
        state.suppressSearchChange = true;
        modSearchInput.text = "";
        state.suppressSearchChange = false;
        modSearch.hint.visible = true;
        clearSearchBtn.visible = false;
    }

    // SkinCatalog::Browse measures UTF-8 bytes. Panorama strings use UTF-16.
    function utf8Prefix(text, limit) {
        var end = 0;
        while (end < text.length) {
            var c = text.charCodeAt(end);
            var bytes = c < 0x80 ? 1 : (c < 0x800 ? 2 : 3);
            if (c >= 0xd800 && c <= 0xdfff) {
                var low = text.charCodeAt(end + 1);
                if (c > 0xdbff || !(low >= 0xdc00 && low <= 0xdfff)) break;
                bytes = 4;
            }
            if (bytes > limit) break;
            limit -= bytes;
            end += bytes === 4 ? 2 : 1;
        }
        return text.slice(0, end);
    }

    function triggerBrowse(page) {
        ++state.searchGeneration;
        if (!state.open || state.tab !== "heroes" || state.activeHeroId <= 0) return;
        var q = utf8Prefix(String(modSearchInput.text || ""), 256);
        sendRpc({
            cmd: "browse",
            category: state.activeHeroId,
            page: page || 1,
            search: q,
            sort: state.sortMode
        });
    }

    modSearchInput.SetPanelEvent("oninputsubmit", function () {
        triggerBrowse(1);
    });
    modSearchInput.SetPanelEvent("ontextentrychange", function () {
        if (state.suppressSearchChange || !state.open || state.tab !== "heroes" || !state.activeHeroId) return;
        modSearch.hint.visible = !modSearchInput.text;
        clearSearchBtn.visible = !!modSearchInput.text;
        var gen = ++state.searchGeneration;
        $.Schedule(0.45, function () {
            if (state.searchGeneration === gen && isValid(modSearchInput)) {
                triggerBrowse(1);
            }
        });
    });
)SKINMOD_JS";

inline constexpr const char kScriptPart3[] = R"SKINMOD_JS(
    function scrollingList(parent, id) {
        return makePanel(parent, id, {
            width: "100%", height: FILL, flowChildren: "down", overflow: "squish scroll"
        });
    }
    var heroGridList = scrollingList(body, "SkinModHeroGridList");
    var skiesGridList = scrollingList(body, "SkinModSkiesGrid");
    var installedView = scrollingList(body, "SkinModInstalledView");
    var serverView = makePanel(body, "SkinModServerView", {
        width: "100%", height: FILL, flowChildren: "right"
    });
    var regionList = scrollingList(serverView, "SkinModServerRegions");
    applyStyles(regionList, { width: "246px", height: "100%", marginRight: "18px" });
    var serverContent = makePanel(serverView, "", { width: FILL, height: "100%", flowChildren: "down" });
    var routeInfo = makePanel(serverContent, "", {
        width: "100%", height: "70px", flowChildren: "right", padding: "11px 15px",
        backgroundColor: PAL.bar, border: LINE, borderRadius: "10px", marginBottom: "12px"
    });
    var routeText = makePanel(routeInfo, "", { width: FILL, flowChildren: "down", verticalAlign: "center" });
    var routeTitle = makeLabel(routeText, "SkinModRouteTitle", "", {
        fontWeight: "bold", fontSize: "16px", color: PAL.text, width: "100%", whiteSpace: "nowrap", textOverflow: "ellipsis"
    });
    var routeHint = makeLabel(routeText, "SkinModRouteHint", "", {
        color: PAL.muted, fontSize: "14px", marginTop: "5px"
    });
    var serverClear = makeButton(routeInfo, "SkinModClearServers", "Снять все", {
        width: "108px", marginLeft: "12px", onClick: function () {
            setServerCodes([]);
        }
    });
    var cityList = scrollingList(serverContent, "SkinModCities");
    var catalogSection = makePanel(body, "SkinModCatalogSection", {
        width: "100%", height: FILL, flowChildren: "right"
    });
    var detailPane = makePanel(catalogSection, "SkinModDetailPane", {
        width: "34%", height: "100%", flowChildren: "down", overflow: "squish scroll",
        backgroundColor: PAL.card, border: LINE, borderRadius: "12px", marginRight: "16px", padding: "16px"
    });
    var modGridPane = scrollingList(catalogSection, "SkinModModGridPane");
    applyStyles(modGridPane, { width: FILL, height: "100%" });

    var footer = makePanel(modal, "SkinModFooter", {
        width: "100%", height: "47px", flowChildren: "right", padding: "0px 23px",
        borderRadius: "0px 0px 15px 15px",
        borderTop: LINE, backgroundColor: PAL.bar
    });
    var statusDot = makePanel(footer, "", {
        width: "8px", height: "8px", borderRadius: "50%", backgroundColor: PAL.accent, verticalAlign: "center"
    });
    var statusArea = makePanel(footer, "", {
        width: FILL, flowChildren: "down", verticalAlign: "center", marginLeft: "10px", marginRight: "16px"
    });
    var statusLabel = makeLabel(statusArea, "SkinModStatus", "", {
        width: "100%", fontSize: "14px", color: PAL.muted, whiteSpace: "nowrap", textOverflow: "ellipsis"
    });
    var progressTrack = makePanel(statusArea, "SkinModDownloadTrack", {
        width: "100%", height: "7px", marginTop: "7px", borderRadius: "4px", backgroundColor: "#30473c"
    });
    var progressFill = makePanel(progressTrack, "SkinModDownloadFill", {
        width: "0%", height: "100%", borderRadius: "4px", backgroundColor: PAL.accent
    });
    progressTrack.visible = false;
    var cacheControls = cacheButtons();
    var closeHint = makeLabel(footer, "", "Esc    Свернуть", {
        color: PAL.muted, fontSize: "14px", verticalAlign: "center", marginLeft: "16px"
    });
    var skyReset = makeButton(footer, "SkinModSkyResetBtn", "Снять", {
        icon: ICON.remove, height: "32px", onClick: function () { sendRpc({ cmd: "select_sky", pak: 0 }); }
    });
    var actions = makePanel(footer, "SkinModActions", {
        verticalAlign: "center", height: "40px", flowChildren: "right"
    });
    var resetHeroBtn = makeButton(actions, "SkinModResetHeroBtn", "Снять", {
        icon: ICON.remove, width: "108px", marginRight: "10px",
        onClick: function () {
            if (state.activeHeroId) sendRpc({ cmd: "clear_hero", category: state.activeHeroId });
        }
    });
    var fileActions = makePanel(actions, "", { height: "100%", flowChildren: "right" });
    var serverAuto = makeButton(footer, "SkinModServerAuto", "Авто", {
        width: "106px", marginRight: "10px", onClick: function () {
            state.serverRegion = "";
            state.serverDraft = "auto";
            listSearch.input.text = "";
            sendRpc({ cmd: "set_server", choice: "auto" });
            renderAll(true);
        }
    });
    var serverApply = makeButton(footer, "SkinModApplyServer", "Применить", {
        icon: ICON.tick, width: "158px", bg: PAL.accent, hoverBg: PAL.accentHover, fg: PAL.bg,
        onClick: function () {
            var choice = state.serverDraft || (state.snap.servers || {}).choice;
            if (choice && choice !== "auto") sendRpc({ cmd: "set_server", choice: choice });
        }
    });

    var statusNames = {
        "Loading skin details": "Загрузка информации о скине…",
        "Preparing skin resources": "Подготовка файлов скина…",
        "Downloaded; choose a variant and Apply": "Скин скачан. Выберите вариант и нажмите «Применить»",
        "Selected; existing heroes update automatically": "Выбор сохранён",
        "Saved selection (runtime inactive)": "Выбор сохранён. Замена отключена",
        "Enabled; applying selected skins": "Скины включены",
        "Disabled; restoring original hero models": "Возвращаем стандартные модели…"
    };

    // Only animate while the total is unknown or we're waiting for another attempt.
    var indeterminate = false;
    var markerPending = false;
    function moveMarker() {
        markerPending = false;
        if (!state.open || !indeterminate || !isValid(progressFill)) return;
        var offset = 38 * (1 - Math.cos(Date.now() / 360));
        setStyle(progressFill, "marginLeft", offset.toFixed(2) + "%");
        markerPending = true;
        $.Schedule(0.05, moveMarker);
    }

    function renderDownload(snap) {
        progressTrack.visible = !!snap.working && !snap.error;
        indeterminate = false;
        if (!progressTrack.visible) return "";
        var total = Number(snap.downloadTotal) || 0;
        var received = Number(snap.downloadBytes) || 0;
        var retry = snap.status === "Retrying download";
        var preparing = snap.status === "Preparing skin resources";
        var ratio = total > 0 ? received / total : Number(snap.progress) || 0;
        ratio = preparing ? 1 : Math.max(0, Math.min(1, ratio));
        indeterminate = retry || (!total && !ratio);
        if (indeterminate) {
            setStyle(progressFill, "width", "24%");
            if (!markerPending) moveMarker();
        } else {
            setStyle(progressFill, "marginLeft", "0%");
            setStyle(progressFill, "width", Number((ratio * 100).toFixed(2)) + "%");
        }
        if (retry) return "Повторная попытка скачивания…";
        var text = preparing ? statusNames[snap.status] : "Скачивание";
        if (!indeterminate) text += " · " + (ratio === 1 ? 100 : Math.min(99, Math.round(ratio * 100))) + "%";
        if (total || received) text += " · " + (formatBytes(received) || "0 Б");
        if (total) text += " из " + formatBytes(total);
        if (!preparing && snap.status && snap.status.indexOf("Downloading ") === 0) text += " · " + snap.status.slice(12);
        return text;
    }

    function renderHeader(snap, inCatalog) {
        var enabled = snap.enabled !== false;
        installedCount.text = String((snap.downloads || []).length);
        tabs.forEach(function (btn) {
            var active = state.tab === btn.__tab;
            var fg = active ? PAL.accent : PAL.muted;
            btn.__baseBg = active ? PAL.chosen : PAL.clear;
            setStyle(btn, "backgroundColor", btn.__baseBg);
            setStyle(btn, "border", "1px solid " + (active ? "#176143" : PAL.clear));
            setStyle(btn.__label, "color", fg);
            if (btn.__icon) setStyle(btn.__icon, "washColor", fg);
            if (btn.__signal) btn.__signal.forEach(function (bar) { setStyle(bar, "backgroundColor", fg); });
        });
        enabledLabel.text = enabled ? "Включено" : "Выключено";
        setStyle(switchTrack, "backgroundColor", enabled ? PAL.accent : PAL.muted);
        setStyle(knob, "horizontalAlign", enabled ? "right" : "left");

        var download = renderDownload(snap);
        var status = statusNames[snap.status] || snap.status;
        if (snap.loading) status = "Загрузка каталога…";
        else if (!enabled) status = snap.status === "Downloaded; choose a variant and Apply"
            ? "Скин скачан. Замена скинов отключена" : "Скины отключены";
        else if (!status && snap.runtime && !snap.runtime.ready) status = "Замена скинов недоступна";
        statusLabel.text = snap.error || download || status || "Каталог загружен";
        setStyle(statusDot, "backgroundColor", snap.error ? PAL.danger : enabled || download ? PAL.accent : PAL.dim);
        setStyle(statusLabel, "color", snap.error ? PAL.danger : PAL.muted);
        var servers = state.tab === "servers";
        setStyle(footer, "height", inCatalog || servers ? "71px" : "47px");
        actions.visible = inCatalog;
        serverAuto.visible = serverApply.visible = servers;
        closeHint.visible = !inCatalog && !servers && state.tab !== "installed";
        cacheControls(snap);
        skyReset.visible = state.tab === "skyboxes" && !!(snap.skies && (snap.skies.current || snap.skies.pending));
        backBtn.visible = catalogTools.visible = modSearch.box.visible = inCatalog;
        clearSearchBtn.visible = inCatalog && !!modSearchInput.text;
        listSearch.box.visible = listSort.visible = listRefresh.visible = !inCatalog;
        if (!inCatalog) {
            var heroes = state.tab === "heroes";
            var skies = state.tab === "skyboxes";
            pageTitle.text = servers ? "Регион и город" : heroes ? "Выбор героя" : skies ? "Скайбоксы" : "Установленные";
            listSearch.hint.text = servers ? "Поиск города или кода" :
                heroes ? "Поиск героя" : skies ? "Поиск скайбокса" : "Поиск по герою или скину";
            listSearch.hint.visible = !listSearch.input.text;
            listSort.__label.text = (servers ? ["По пингу", "Имя А–Я"] :
                ["Имя А–Я", "Имя Я–А", "Больше скинов"])[state.listOrder];
            setIconTile(listSort.__icon, state.listOrder ? ICON.desc : ICON.asc);
        }
    }

    function searchQuery() {
        return String(listSearch.input.text || "").trim().toLowerCase();
    }

    function filterRows(items) {
        var query = searchQuery();
        var rows = items.filter(function (row) {
            return !query || (row.name + " " + (row.subtitle || "")).toLowerCase().indexOf(query) !== -1;
        });
        rows.sort(function (a, b) {
            if (state.listOrder === 2 && a.count !== b.count) return (b.count || 0) - (a.count || 0);
            var first = a.name.toLowerCase(), second = b.name.toLowerCase();
            var order = first < second ? -1 : first > second ? 1 : 0;
            return state.listOrder === 1 ? -order : order;
        });
        return rows;
    }

    function emptyLabel(parent, text) {
        makeLabel(parent, "", text, {
            color: PAL.muted, fontSize: "16px", marginTop: "55px", horizontalAlign: "center"
        });
    }

    // Equal-width rows leave room for Panorama's scroll bar at any UI scale.
    function grid(parent, rows, columns, height, render) {
        for (var start = 0; start < rows.length; start += columns) {
            var row = makePanel(parent, "", {
                width: "100%", height: height, flowChildren: "right", marginTop: start ? "10px" : "0px"
            });
            for (var col = 0; col < columns; col++) {
                var cell = makePanel(row, "", {
                    width: FILL, height: "100%", marginLeft: col ? "10px" : "0px"
                });
                if (start + col < rows.length) render(cell, rows[start + col]);
            }
        }
    }

    function cardButton(parent, id, selected, onClick) {
        var btn = $.CreatePanel("Button", parent, id);
        var bg = selected ? PAL.chosen : PAL.card;
        btn.hittest = true;
        applyStyles(btn, {
            width: "100%", height: "100%", borderRadius: "10px",
            backgroundColor: bg, border: selected ? "1px solid " + PAL.accent : LINE
        });
        styleButtonHover(btn, bg, PAL.hover);
        btn.SetPanelEvent("onactivate", onClick);
        return btn;
    }

    function skinCount(n) {
        var last = n % 10, lastTwo = n % 100;
        var word = lastTwo >= 11 && lastTwo <= 14 ? "скинов" :
                   last === 1 ? "скин" : last >= 2 && last <= 4 ? "скина" : "скинов";
        return n + " " + word;
    }

    function resetSelection() {
        state.selectedModId = 0;
        state.selectedFileId = 0;
        state.selectedVariantIdx = 0;
        state.screenshotIdx = 0;
        state.fileDropdownOpen = false;
        state.variantDropdownOpen = false;
    }

    function openHero(hero) {
        state.activeHeroId = hero.id;
        resetSelection();
        clearModSearch();
        triggerBrowse(1);
        renderAll(true);
    }

)SKINMOD_JS";

inline constexpr const char kScriptPart4[] = R"SKINMOD_JS(
    function renderHeroesGrid(snap, force) {
        var heroes = filterRows(snap.heroes || []);
        itemCount.text = String(heroes.length);
        var key = JSON.stringify([heroes, snap.choices, snap.atlasReady, !heroes.length && snap.loading]);
        if (!force && state.keys.heroes === key) return;
        state.keys.heroes = key;
        clearChildren(heroGridList);
        if (!heroes.length) {
            emptyLabel(heroGridList, snap.loading ? "Загрузка героев…" : "Герои не найдены");
            return;
        }
        grid(heroGridList, heroes, 6, "82px", function (cell, hero) {
            var active = !!(snap.choices && snap.choices[hero.id]);
            var card = cardButton(cell, "SkinModHero_" + hero.id, active, function () { openHero(hero); });
            var accent = portraitColors[portraitIds.indexOf(hero.id)] || "19ce84";
            if (!active) {
                var tint = makePanel(card, "", {
                    width: "74%", height: "100%", marginLeft: "5px",
                    backgroundColor: "gradient( linear, 0% 0%, 100% 0%, from( #" + accent + "17 ), to( #" + accent + "00 ) )"
                });
                tint.hittest = false;
            }
            var content = makePanel(card, "", {
                width: "100%", height: "100%", padding: "0px 9px", flowChildren: "right"
            });
            portrait(content, hero, "68px");
            var info = makePanel(content, "", {
                width: FILL, marginLeft: "10px", flowChildren: "down", verticalAlign: "center"
            });
            makeLabel(info, "", hero.name, {
                width: "100%", color: PAL.text, fontSize: "15px", fontWeight: "bold",
                maxHeight: "36px", whiteSpace: "normal", textOverflow: "ellipsis"
            });
            makeLabel(info, "", skinCount(hero.count || 0), {
                width: "100%", fontSize: "13px", color: PAL.muted, marginTop: "5px",
                whiteSpace: "nowrap", textOverflow: "ellipsis"
            });
            if (active) checkMark(card);
        });
    }
    // HUD and dashboard share the catalog but can have different heroes selected.
    function isCurrentCatalog(heroId) {
        return state.open && state.tab === "heroes" && heroId > 0 &&
               state.activeHeroId === heroId && !!state.snap && state.snap.hero === heroId;
    }

    function selectMod(heroId, id) {
        if (!isCurrentCatalog(heroId) || !findMod(state.snap, id)) return;
        resetSelection();
        state.selectedModId = id;
        sendRpc({ cmd: "details", mod: id });
        renderCatalogPane(state.snap, true);
    }

    function renderCatalogPane(snap, force) {
        var heroId = state.activeHeroId;
        var hero = findHero(snap, heroId);
        var current = isCurrentCatalog(heroId);
        var active = (snap.choices || {})[heroId];
        var page = current ? snap.page || 1 : 1;
        var total = current ? snap.total || 0 : 0;
        var mods = current ? snap.mods || [] : [];
        pageTitle.text = hero ? hero.name : "Герой #" + heroId;
        itemCount.text = String(current && !snap.loading ? total : (hero ? hero.count : 0));
        resetHeroBtn.visible = !!active;
        pageLabel.text = page + " / " + Math.max(1, Math.ceil(total / 24));
        setButtonEnabled(prevPageBtn, current && !snap.loading && page > 1);
        setButtonEnabled(nextPageBtn, current && !snap.loading && snap.hasMore);

        var key = JSON.stringify([heroId, current, page, snap.loading, state.selectedModId, active,
            mods.map(function (mod) {
                return [mod.id, mod.name, mod.thumbnailVtex, hasAnyDownloadForMod(snap, mod.id)];
            })
        ]);
        if (force || key !== state.keys.mods) {
            state.keys.mods = key;
            clearChildren(modGridPane);
            if (!current) {
                makeButton(modGridPane, "SkinModReloadCatalogBtn", "Загрузить скины", {
                    icon: ICON.refresh, onClick: function () { triggerBrowse(1); }
                });
            } else if (!mods.length) {
                emptyLabel(modGridPane, snap.loading ? "Загрузка скинов…" : "Скины не найдены");
            } else {
                var columns = findMod(snap, state.selectedModId) || mods.length <= 6 ? 3 : 4;
                grid(modGridPane, mods, columns, mods.length <= 6 ? "300px" : "194px", function (cell, mod) {
                    var selected = mod.id === state.selectedModId;
                    var applied = !!active && active.mod === mod.id;
                    var card = cardButton(cell, "SkinModCard_" + mod.id, selected || applied, function () {
                        selectMod(heroId, mod.id);
                    });
                    var content = makePanel(card, "", {
                        width: "100%", height: "100%", flowChildren: "down", padding: "7px"
                    });
                    var imageBox = makePanel(content, "", {
                        width: "100%", height: FILL, borderRadius: "7px", backgroundColor: PAL.bg
                    });
                    preview(imageBox, mod.thumbnailVtex, "Загрузка…", "Превью недоступно");
                    var label = makePanel(content, "", {
                        width: "100%", height: "46px", padding: "4px 4px 0px 4px"
                    });
                    makeLabel(label, "", mod.name || ("Мод #" + mod.id), {
                        width: "100%", textAlign: "center", fontSize: "15px", fontWeight: "bold",
                        color: PAL.text, verticalAlign: "center", whiteSpace: "normal", textOverflow: "ellipsis"
                    });
                    if (selected || (applied && !state.selectedModId)) checkMark(card);
                    if (hasAnyDownloadForMod(snap, mod.id)) {
                        makeLabel(card, "", applied ? "Применён" : "Скачан", {
                            backgroundColor: "#08120ee8", borderRadius: "6px", color: PAL.accent,
                            padding: "4px 8px", marginTop: "12px", marginLeft: "12px", fontSize: "12px"
                        });
                    }
                });
            }
        }
        renderDetailPane(force);
    }

    function primaryButton(parent, id, label, onClick) {
        return makeButton(parent, id, label, {
            icon: ICON.tick, bg: PAL.accent, fg: PAL.bg, hoverBg: PAL.accentHover,
            border: "1px solid " + PAL.accent, padding: "0px 18px", onClick: onClick
        });
    }

    function selector(parent, id, options, current, expanded, toggle, choose) {
        var text = options[current] + (options.length > 1 ? (expanded ? "  ▲" : "  ▼") : "");
        makeButton(parent, id, text, {
            width: "100%", marginBottom: "5px", bg: PAL.bg,
            onClick: function () { if (options.length > 1) toggle(); }
        });
        if (!expanded || options.length < 2) return;
        var menu = makePanel(parent, "", {
            width: "100%", maxHeight: "155px", overflow: "squish scroll",
            flowChildren: "down", marginBottom: "6px"
        });
        options.forEach(function (name, index) {
            makeButton(menu, "", name, {
                width: "100%", height: "34px", marginBottom: "3px",
                bg: index === current ? PAL.chosen : PAL.card,
                fg: index === current ? PAL.accent : PAL.text,
                onClick: function () { choose(index); }
            });
        });
    }

    function renderScreenshots(mod) {
        var shots = mod.imageVtexes || [];
        if (state.screenshotIdx >= shots.length) state.screenshotIdx = 0;
        var shotBox = makePanel(detailPane, "", {
            width: "100%", height: "244px", backgroundColor: PAL.bg,
            borderRadius: "9px", marginBottom: "14px"
        });
        var uri = shots[state.screenshotIdx] || mod.thumbnailVtex;
        preview(shotBox, uri, "Загрузка превью…", "Превью недоступно", mod.thumbnailVtex);
        if (shots.length <= 1) return;
        [-1, 1].forEach(function (direction) {
            var arrow = makeButton(shotBox, "", "", {
                icon: ICON.back, bg: "#08120edb", width: "32px", height: "34px", padding: "0px",
                marginLeft: "6px", marginRight: "6px",
                onClick: function () {
                    state.screenshotIdx = (state.screenshotIdx + direction + shots.length) % shots.length;
                    renderDetailPane(true);
                }
            });
            setStyle(arrow, "horizontalAlign", direction < 0 ? "left" : "right");
            if (direction > 0) setStyle(arrow.__icon, "transform", "rotateZ(180deg)");
        });
        makeLabel(shotBox, "", (state.screenshotIdx + 1) + " / " + shots.length, {
            horizontalAlign: "center", verticalAlign: "bottom", marginBottom: "8px",
            padding: "3px 8px", backgroundColor: "#08120edb", color: PAL.text,
            borderRadius: "6px", fontSize: "12px"
        });
    }

    function detailCaption(text) {
        makeLabel(detailPane, "", text, {
            color: PAL.muted, fontSize: "13px", marginBottom: "6px", marginTop: "8px"
        });
    }

    function renderDetailPane(force) {
        var snap = state.snap || {};
        var heroId = state.activeHeroId;
        var mod = isCurrentCatalog(heroId) ? findMod(snap, state.selectedModId) : null;
        var choice = (snap.choices || {})[heroId];
        var files = mod && mod.files ? mod.files : [];
        var activeFile = choice && mod && choice.mod === mod.id ? choice.file : 0;
        var wantedFile = state.selectedFileId || activeFile;
        // The first file in a profile may be an optional icon pack.
        if (!wantedFile && mod) {
            var cached = findDownload(snap, mod.id, 0);
            if (cached) wantedFile = cached.file;
        }
        var fileIndex = 0;
        for (var i = 0; i < files.length; i++) {
            if (files[i].id === wantedFile) fileIndex = i;
        }
        var file = files[fileIndex];
        if (file && state.selectedFileId !== file.id) {
            state.selectedFileId = file.id;
            state.selectedVariantIdx = activeFile === file.id ? choice.variant : 0;
        }
        var dl = file ? findDownload(snap, mod.id, file.id) : null;
        var variants = dl && dl.variants ? dl.variants : [];
        if (state.selectedVariantIdx >= variants.length) state.selectedVariantIdx = 0;
        var key = JSON.stringify([heroId, mod, choice, dl, snap.working,
            state.selectedFileId, state.selectedVariantIdx, state.screenshotIdx,
            state.fileDropdownOpen, state.variantDropdownOpen]);
        if (!force && key === state.keys.detail) return;
        state.keys.detail = key;
        clearChildren(detailPane);
        clearChildren(fileActions);
        detailPane.visible = !!mod;
        if (!mod) return;

        renderScreenshots(mod);
        makeLabel(detailPane, "", mod.name, {
            width: "100%", fontSize: "19px", fontWeight: "bold", color: PAL.text,
            whiteSpace: "normal", maxHeight: "48px", textOverflow: "ellipsis"
        });
        var meta = [];
        if (mod.author) meta.push(mod.author);
        if (mod.downloads) meta.push(formatCount(mod.downloads) + " загрузок");
        if (mod.likes) meta.push(formatCount(mod.likes) + " ♥");
        if (meta.length) detailCaption(meta.join("   ·   "));
        if (mod.tags && mod.tags.length) detailCaption(mod.tags.slice(0, 4).join("   ·   "));

        if (file) {
            detailCaption("Файл");
            selector(detailPane, "SkinModFileSelector", files.map(function (f) {
                return f.name + (f.bytes ? " · " + formatBytes(f.bytes) : "");
            }), fileIndex, state.fileDropdownOpen, function () {
                state.fileDropdownOpen = !state.fileDropdownOpen;
                state.variantDropdownOpen = false;
                renderDetailPane(true);
            }, function (index) {
                state.selectedFileId = files[index].id;
                state.selectedVariantIdx = 0;
                state.fileDropdownOpen = false;
                renderDetailPane(true);
            });
        } else {
            detailCaption(snap.status === "Loading skin details" ? "Загрузка файлов…" : "Нет доступных файлов");
        }
        if (variants.length) {
            detailCaption("Вариант");
            selector(detailPane, "SkinModVariantSelector", variants.map(variantName),
                state.selectedVariantIdx, state.variantDropdownOpen, function () {
                    state.variantDropdownOpen = !state.variantDropdownOpen;
                    state.fileDropdownOpen = false;
                    renderDetailPane(true);
                }, function (index) {
                    state.selectedVariantIdx = index;
                    state.variantDropdownOpen = false;
                    renderDetailPane(true);
                });
        }

        if (mod.url) {
            makeButton(detailPane, "SkinModGameBananaBtn", "Открыть на GameBanana", {
                width: "100%", fg: PAL.accent,
                onClick: function () { sendRpc({ cmd: "open_url", url: mod.url }); }
            });
        }

        function isCurrentFile() {
            return isCurrentCatalog(heroId) && state.selectedModId === mod.id && file &&
                   state.selectedFileId === file.id && !!findMod(state.snap, mod.id);
        }
        if (dl) {
            var apply = primaryButton(fileActions, "SkinModApplyBtn", "Применить", function () {
                if (isCurrentFile()) sendRpc({
                    cmd: "select", category: heroId, mod: mod.id, file: file.id, variant: state.selectedVariantIdx
                });
            });
            setButtonEnabled(apply, variants.length > 0 && !snap.working);
        } else {
            var download = primaryButton(fileActions, "SkinModDownloadBtn", snap.working ? "Загрузка…" : "Скачать", function () {
                if (isCurrentFile()) sendRpc({ cmd: "download", mod: mod.id, file: file.id });
            });
            setButtonEnabled(download, !!file && !snap.working);
        }
    }

    function variantName(variant, index) {
        return variant.name === "Default variant" ? "Основной" : variant.name || "Вариант " + (index + 1);
    }
)SKINMOD_JS";

inline constexpr const char kScriptPart5[] = R"SKINMOD_JS(
    function cacheButtons() {
        var clear = makeButton(footer, "SkinModClearCache", "Очистить кэш", {
            icon: ICON.remove, height: "33px",
            onClick: function () {
                state.confirmCache = true;
                renderAll(false);
            }
        });
        var cancelBtn = makeButton(footer, "SkinModCancelCache", "Отмена", {
            height: "33px", onClick: cancel
        });
        var confirm = makeButton(footer, "SkinModConfirmCache", "Очистить", {
            height: "33px", marginLeft: "8px", fg: PAL.danger,
            onClick: function () {
                if (!state.confirmCache || state.tab !== "installed") return;
                state.confirmCache = false;
                state.showCleanup = true;
                state.heroesRefreshedOnce = false;
                sendRpc({ cmd: "clear_cache" });
                renderAll(false);
            }
        });
        return function (snap) {
            var installed = state.tab === "installed";
            var busy = snap.working || snap.loading || snap.cacheBusy || snap.clearingCache;
            if (busy || !installed) state.confirmCache = false;
            clear.visible = installed && !state.confirmCache;
            setButtonEnabled(clear, !busy);
            cancelBtn.visible = confirm.visible = state.confirmCache;
            if (state.confirmCache) {
                statusLabel.text = "Удалить превью и временные файлы? Скины и настройки сохранятся.";
                setStyle(statusLabel, "color", PAL.text);
            } else if (installed && snap.clearingCache) {
                statusLabel.text = "Очистка кэша…";
            } else if (installed && state.showCleanup && snap.cacheReport && !snap.error && !snap.working && !snap.loading && !snap.status) {
                statusLabel.text = snap.cacheReport;
            }
        };
    }

    function renderSkiesTab(snap, force) {
        var skies = snap.skies || {};
        var items = filterRows((skies.items || []).map(function (sky) {
            var name = sky.name.replace(/^Realistic /, "Реализм ").replace(/^Anime /, "Аниме ");
            return { name: name, pak: sky.pak, preview: sky.previewVtex };
        }));
        itemCount.text = String(items.length);
        var key = JSON.stringify([items, skies.current, skies.pending, skies.loading]);
        if (!force && state.keys.skies === key) return;
        state.keys.skies = key;
        clearChildren(skiesGridList);
        if (!items.length) {
            emptyLabel(skiesGridList, skies.loading ? "Загрузка скайбоксов…" : "Скайбоксы не найдены");
            return;
        }
        grid(skiesGridList, items, 3, "242px", function (cell, sky) {
            var active = skies.current === sky.pak;
            var pending = skies.pending === sky.pak;
            var card = cardButton(cell, "SkinModSky_" + sky.pak, active || pending, function () {
                sendRpc({ cmd: "select_sky", pak: active ? 0 : sky.pak });
            });
            var content = makePanel(card, "", {
                width: "100%", height: "100%", padding: "7px", flowChildren: "down"
            });
            var box = makePanel(content, "", {
                width: "100%", height: FILL, backgroundColor: PAL.bg, borderRadius: "7px"
            });
            preview(box, sky.preview, skies.loading ? "Загрузка…" : sky.name, "Превью недоступно");
            makeLabel(content, "", sky.name + (pending ? " · Загрузка…" : active ? " · Снять" : ""), {
                color: active ? PAL.accent : PAL.text, fontSize: "16px", fontWeight: "bold",
                marginTop: "11px", marginBottom: "5px", horizontalAlign: "center"
            });
            if (active) checkMark(card);
        });
    }

    function installedRows(snap) {
        var rows = [];
        var choices = snap.choices || {};
        (snap.downloads || []).forEach(function (download) {
            var matches = Object.keys(choices).filter(function (id) {
                return choices[id].mod === download.mod && choices[id].file === download.file;
            });
            if (!matches.length) matches.push("");
            matches.forEach(function (id) {
                var category = Number(id) || download.category || 0;
                var hero = findHero(snap, category);
                var isSky = category === 1 || download.mod === 600744;
                var title = isSky ? "Скайбокс" : hero ? hero.name : category ? "Герой #" + category : "GameBanana";
                rows.push({
                    name: title, subtitle: download.name, hero: hero, category: category, sky: isSky,
                    download: download, active: id ? choices[id] : null
                });
            });
        });
        return filterRows(rows);
    }

    function renderInstalledTab(snap, force) {
        var rows = installedRows(snap);
        itemCount.text = String(rows.length);
        var key = JSON.stringify([rows, state.installedVariantByKey, state.installedDropdownKey, snap.atlasReady]);
        if (!force && state.keys.installed === key) return;
        state.keys.installed = key;
        clearChildren(installedView);
        if (!rows.length) {
            emptyLabel(installedView, searchQuery() ? "Ничего не найдено" : "Пока нет скачанных скинов");
            return;
        }
        rows.forEach(function (row) {
            var d = row.download;
            var variants = d.variants || [];
            var id = d.mod + "_" + d.file + "_" + row.category;
            var selected = state.installedVariantByKey[id];
            if (selected === undefined || selected >= variants.length) selected = row.active ? row.active.variant : 0;
            var box = makePanel(installedView, "", {
                width: "100%", flowChildren: "down", padding: "10px 14px", marginBottom: "10px",
                backgroundColor: row.active ? PAL.chosen : PAL.card, borderRadius: "10px",
                border: row.active ? "1px solid " + PAL.accent : LINE
            });
            var line = makePanel(box, "", { width: "100%", height: "62px", flowChildren: "right" });
            if (row.hero) portrait(line, row.hero, "60px");
            else icon(line, row.sky ? ICON.skies : ICON.installed, "36px", PAL.muted);
            var info = makePanel(line, "", {
                width: FILL, verticalAlign: "center", flowChildren: "down", marginLeft: "14px", marginRight: "12px"
            });
            makeLabel(info, "", row.name, { color: PAL.text, fontSize: "16px", fontWeight: "bold" });
            makeLabel(info, "", row.subtitle || "Мод #" + d.mod, {
                width: "100%", fontSize: "14px", color: PAL.muted, marginTop: "4px",
                whiteSpace: "nowrap", textOverflow: "ellipsis"
            });
            if (row.sky) {
                makeButton(line, "", "Скайбоксы", {
                    icon: ICON.skies, marginRight: "10px", onClick: function () { setActiveTab("skyboxes"); }
                });
            } else if (row.category && variants.length) {
                if (variants.length > 1) {
                    var dropdown = makePanel(line, "", {
                        width: "240px", height: "38px", marginRight: "10px", verticalAlign: "center"
                    });
                    makeButton(dropdown, "", variantName(variants[selected], selected) + "  ▼", {
                        width: "100%", bg: PAL.bg, onClick: function () {
                            state.installedDropdownKey = state.installedDropdownKey === id ? "" : id;
                            renderInstalledTab(snap, true);
                        }
                    });
                }
                if (!row.active || row.active.variant !== selected) {
                    primaryButton(line, "", "Применить", function () {
                        state.installedDropdownKey = "";
                        sendRpc({ cmd: "select", category: row.category, mod: d.mod, file: d.file, variant: selected });
                    });
                }
            }
            if (row.active) {
                makeButton(line, "", "Снять", {
                    icon: ICON.remove, marginLeft: "10px",
                    onClick: function () {
                        state.installedDropdownKey = "";
                        sendRpc(row.sky ? { cmd: "select_sky", pak: 0 } : { cmd: "clear_hero", category: row.category });
                    }
                });
            }
            if (state.installedDropdownKey === id) {
                variants.forEach(function (variant, index) {
                    makeButton(box, "", variantName(variant, index), {
                        width: "100%", marginBottom: "4px", fg: selected === index ? PAL.accent : PAL.text,
                        onClick: function () {
                            state.installedVariantByKey[id] = index;
                            state.installedDropdownKey = "";
                            renderInstalledTab(snap, true);
                        }
                    });
                });
            }
        });
    }

    function signalBars(parent, level, color) {
        var group = makePanel(parent, "", {
            width: "20px", height: "16px", flowChildren: "right", verticalAlign: "center", marginRight: "7px"
        });
        group.hittest = false;
        var bars = [];
        for (var i = 0; i < 4; i++) {
            var bar = makePanel(group, "", {
                width: "3px", height: (4 + i * 4) + "px", verticalAlign: "bottom", marginRight: "2px",
                borderRadius: "1px", backgroundColor: i < level ? color : "#394a43"
            });
            bar.hittest = false;
            bars.push(bar);
        }
        return bars;
    }

    // Players reported Russian-speaking lobbies in Stockholm, Helsinki and Warsaw.
    // This is a city-level hint only, unrelated to the game's region_mode.
    // https://forums.playdeadlock.com/threads/getting-mm-on-russian-servers.37832/
    // https://www.reddit.com/r/DeadlockTheGame/comments/1xhlpho/
    // https://www.reddit.com/r/DeadlockTheGame/comments/1xl0zp4/
    // https://www.reddit.com/r/DeadlockTheGame/comments/1xhs6s0/
    function hasRuReports(node) {
        return node && (node.code === "sto" || node.code === "sto2" || node.code === "dsto" ||
                        node.code === "hel" || node.code === "dhel" || node.code === "waw");
    }

    function setServerCodes(codes) {
        state.serverDraft = codes.length ? codes.join(",") : "auto";
        if (!codes.length && state.serverRegion === "picked") state.serverRegion = "";
        renderAll(true);
    }

    function serverCheckbox(parent, checked) {
        var box = makePanel(parent, "", {
            width: "17px", height: "17px", borderRadius: "5px", verticalAlign: "center", marginLeft: "6px",
            border: "1px solid " + (checked ? PAL.accent : "#566b62"),
            backgroundColor: checked ? PAL.accent : PAL.bg
        });
        box.hittest = false;
        if (checked) setStyle(icon(box, ICON.tick, "14px", PAL.bg), "horizontalAlign", "center");
    }

)SKINMOD_JS";

inline constexpr const char kScriptPart6[] = R"SKINMOD_JS(
    function renderServers(snap, force) {
        var net = snap.servers || {};
        var nodes = net.nodes || [];
        var query = searchQuery();
        var ruSearch = /^(ru\??|ру|рус|русский|русский подбор|россия)$/.test(query);
        var choice = state.serverDraft || net.choice || "auto";
        var codes = choice !== "auto" && /^[a-z]/.test(choice) ? choice.split(",") : [];
        if (!codes.length && state.serverRegion === "picked") state.serverRegion = "";
        var ruFilter = state.serverRegion === "RU" || ruSearch;
        var regionChoice = !codes.length && choice !== "auto" && !ruFilter && !!state.serverDraft;
        function checked(node) { return codes.indexOf(node.code) !== -1; }
        function inRegion(node, id) {
            if (id === "picked") return checked(node);
            return id === "RU" ? hasRuReports(node) : !id || node.region === id;
        }
        var regions = [
            ["", "Все регионы"], ["picked", "Выбранные"], ["EU", "Европа"], ["RU", "По отзывам"],
            ["NA", "Северная Америка"], ["SA", "Южная Америка"],
            ["AS", "Азия"], ["ME", "Ближний Восток"], ["OC", "Океания"], ["AF", "Африка"]
        ];
        var activeCodes = Array.isArray(net.active) ? net.active.filter(Boolean) :
            (net.active ? String(net.active).split(",").filter(Boolean) : []);
        var byCode = {}, pool = [], reachable = [];
        nodes.forEach(function (node) {
            byCode[node.code] = node;
            if (regionChoice ? node.region !== choice : !checked(node)) return;
            if (node.ping === -1) return;
            pool.push(node);
            if (node.ping >= 0) reachable.push(node);
        });
        function title(node) { return (node.region ? node.region + " · " : "") + node.city; }
        function latency(node) {
            return node.ping >= 0 ? node.ping + " мс" : node.ping === -1 ? "Нет связи" : "Нет замера";
        }
        function pingRange(list) {
            var min = 1e9, max = -1;
            list.forEach(function (node) {
                if (node.ping >= 0) {
                    if (node.ping < min) min = node.ping;
                    if (node.ping > max) max = node.ping;
                }
            });
            if (max < 0) return "Нет замера";
            return min === max ? min + " мс" : min + "–" + max + " мс";
        }
        function shortNames(list, limit) {
            var ordered = list.slice().sort(function (a, b) {
                return (a.ping < 0 ? 1e9 : a.ping) - (b.ping < 0 ? 1e9 : b.ping);
            });
            var names = ordered.slice(0, limit).map(function (node) { return node.city; });
            if (ordered.length > limit) names.push("+" + (ordered.length - limit));
            return names.join(", ");
        }
        // Keep unavailable saved entries removable without offering them as routes.
        var rows = state.serverRegion === "picked" ? codes.map(function (code) {
            return byCode[code] || { code: code, region: code.toUpperCase(), city: "Недоступен", ping: -1 };
        }) : nodes;
        var cities = rows.filter(function (node) {
            return inRegion(node, state.serverRegion) &&
                (ruSearch ? hasRuReports(node) : !query || (title(node) + " " + node.code).toLowerCase().indexOf(query) !== -1);
        });
        var visibleCount = cities.filter(checked).length;
        var hidden = codes.length > 0 && !visibleCount;
        var activeNodes = activeCodes.map(function (code) {
            return byCode[code] || { code: code, region: "", city: String(code).toUpperCase(), ping: -2 };
        });
        var activeName = !activeCodes.length ? "Авто · Все серверы" :
            activeNodes.length === 1 ? title(activeNodes[0]) + "  ·  " + latency(activeNodes[0]) :
            "Поиск на " + activeNodes.length + " серверах  ·  " + shortNames(activeNodes, 3);
        var warning = net.error || (!net.ready ? "Выбор серверов Steam пока недоступен." : "");
        var status = net.pending ? "Ожидаем данные Steam для сохранённых серверов…" :
            "Серверы подбора   ·   " + activeName;
        if (!snap.working || !snap.downloadTotal) {
            statusLabel.text = warning || status;
            setStyle(statusLabel, "color", warning ? PAL.danger : PAL.muted);
            setStyle(statusDot, "backgroundColor", warning ? PAL.danger : PAL.accent);
        }
        var summary = "Выбрано " + codes.length;
        if (visibleCount < codes.length) summary += "  ·  Скрыто " + (codes.length - visibleCount);
        routeTitle.text = hidden ? summary + (query ? "  ·  Очисти поиск или добавь ещё серверы" : "  ·  Открой «Выбранные» или добавь ещё серверы") :
            choice === "auto" && (activeCodes.length || net.pending) ? "Отметь серверы или нажми «Авто», чтобы искать везде" :
            !codes.length && !regionChoice ? "Отметь один или несколько серверов либо выбери регион" :
            !reachable.length ? "Нет доступных измерений. Обнови пинг или выбери другие серверы." :
            regionChoice ? "Регион " + choice + "  ·  " + pool.length + " серв.  ·  " + pingRange(reachable) :
            pool.length === 1 ? summary + "  ·  " + title(pool[0]) + "  ·  " + latency(pool[0]) :
            summary + "  ·  " + shortNames(pool, 3) + "  ·  " + pingRange(reachable);
        serverClear.visible = !!codes.length;
        setButtonEnabled(serverApply, !!(net.ready && !hidden && reachable.length > 0));
        setButtonEnabled(serverAuto, !!(activeCodes.length || net.pending || (net.choice && net.choice !== "auto") || codes.length || regionChoice));
        var key = JSON.stringify([nodes, activeCodes, net.ready, net.measuring, choice, regionChoice, state.serverRegion, query, state.listOrder]);
        if (!force && state.keys.servers === key) return;
        state.keys.servers = key;
        clearChildren(regionList);
        clearChildren(cityList);
        regions.forEach(function (row) {
            var id = row[0];
            var active = state.serverRegion === id;
            var count = id === "picked" ? codes.length : nodes.filter(function (node) { return inRegion(node, id); }).length;
            var name = (id && id !== "picked" ? id + "  ·  " : "") + row[1];
            var btn = makeButton(regionList, "SkinModRegion_" + (id || "all"), name, {
                height: "38px", width: "100%", marginBottom: "5px", padding: "0px 12px",
                icon: id === "picked" ? ICON.tick : null,
                border: active ? "1px solid " + PAL.accent : LINE,
                fg: active ? PAL.accent : PAL.text, bg: active ? PAL.chosen : PAL.card,
                onClick: function () {
                    state.serverRegion = id;
                    if (!codes.length) state.serverDraft = id && id !== "RU" ? id : "auto";
                    listSearch.input.text = "";
                    renderAll(true);
                }
            });
            setStyle(btn.__content, "horizontalAlign", "left");
            makeLabel(btn, "", String(count), {
                color: active ? PAL.accent : PAL.muted, fontSize: "13px", verticalAlign: "center", horizontalAlign: "right"
            });
            setButtonEnabled(btn, !id || count > 0);
        });
        var ruHint = ruFilter || cities.some(hasRuReports) || pool.some(hasRuReports);
        routeHint.text = (codes.length > 1 || regionChoice) ?
            "Deadlock будет искать игру одновременно на всех выбранных серверах." +
                (ruHint ? " RU? — по отзывам, не гарантирует RU-подбор." : " Остальные серверы исключены из подбора.") :
            ruHint ? "RU? — отметка по отзывам игроков. Выбор сервера не гарантирует русскоязычный подбор." :
            "Отметь один или несколько серверов — Deadlock будет искать игру только на них.";
        cities.sort(function (a,b) {
            if (!state.listOrder) {
                var diff = (a.ping < 0 ? 100000 : a.ping) - (b.ping < 0 ? 100000 : b.ping);
                if (diff) return diff;
            }
            return a.city < b.city ? -1 : a.city > b.city ? 1 : 0;
        });
        itemCount.text = String(cities.length);
        if (!cities.length) {
            emptyLabel(cityList, query ? "Город не найден" : net.measuring ?
                "Steam измеряет пинг…" : "Нет доступных узлов. Обнови список через несколько секунд.");
            return;
        }
        var columns = (ruFilter || state.serverRegion === "picked") && (cities.length === 4 || cities.length === 2) ? 2 : 3;
        grid(cityList, cities, columns, "74px", function (cell, node) {
            var active = activeCodes.indexOf(node.code) !== -1;
            var picked = checked(node);
            var inPickedRegion = regionChoice && node.region === choice && node.ping !== -1;
            var card = cardButton(cell, "SkinModServer_" + node.code, picked || inPickedRegion, function () {
                if (!picked && (node.ping === -1 || !net.ready)) return;
                var next = codes.slice();
                if (picked) next.splice(next.indexOf(node.code), 1);
                else next.push(node.code);
                setServerCodes(next);
            });
            applyStyles(card, { padding: "11px 13px", flowChildren: "down" });
            var heading = makePanel(card, "", { width: "100%", flowChildren: "right" });
            heading.hittest = false;
            makeLabel(heading, "", title(node), {
                width: FILL, fontSize: "15px", fontWeight: "bold", color: PAL.text,
                whiteSpace: "nowrap", textOverflow: "ellipsis"
            });
            serverCheckbox(heading, picked);
            var line = makePanel(card, "", { width: "100%", flowChildren: "right", marginTop: "9px" });
            line.hittest = false;
            var level = node.ping < 0 ? 0 : node.ping < 60 ? 4 : node.ping < 100 ? 3 : node.ping < 160 ? 2 : 1;
            var color = !level ? PAL.muted : level > 2 ? PAL.accent : level === 2 ? "#f2c774" : PAL.danger;
            signalBars(line, level, color);
            makeLabel(line, "", latency(node), { color: color, fontSize: "13px", verticalAlign: "center" });
            if (hasRuReports(node)) {
                makeLabel(line, "", "RU?", {
                    color: "#f2c774", backgroundColor: "#f2c77418", fontSize: "12px", fontWeight: "bold",
                    verticalAlign: "center", marginLeft: "9px", padding: "1px 5px", borderRadius: "4px"
                });
            }
            spacer(line);
            makeLabel(line, "", (active ? "Активен  ·  " : "") + node.code.toUpperCase(), {
                color: active ? PAL.accent : PAL.muted, fontSize: "13px", verticalAlign: "center"
            });
            if (!picked && (!net.ready || node.ping === -1)) setButtonEnabled(card, false);
        });
    }

    function renderAll(force) {
        var snap = state.snap || {};
        triggerBtn.__label.text = "easychanger [" + vkName(snap.hotkey) + "]";
        if (!state.open) return;
        var inCatalog = state.tab === "heroes" && state.activeHeroId > 0;
        renderHeader(snap, inCatalog);
        heroGridList.visible = state.tab === "heroes" && !inCatalog;
        catalogSection.visible = inCatalog;
        skiesGridList.visible = state.tab === "skyboxes";
        installedView.visible = state.tab === "installed";
        serverView.visible = state.tab === "servers";
        if (inCatalog) renderCatalogPane(snap, force);
        else if (state.tab === "servers") renderServers(snap, force);
        else if (state.tab === "heroes") renderHeroesGrid(snap, force);
        else if (state.tab === "skyboxes") renderSkiesTab(snap, force);
        else renderInstalledTab(snap, force);
    }

    function onUpdate(raw) {
        if (!isValid(uiRoot)) return;
        var parsed = raw;
        if (typeof raw === "string") {
            try {
                parsed = JSON.parse(raw);
            } catch (e) {
                return;
            }
        }
        if (!parsed || typeof parsed !== "object") {
            return;
        }
        state.snap = parsed;
        if (parsed.hero !== state.activeHeroId) {
            resetSelection();
        }
        renderAll(false);
    }

    function onToggle() {
        if (state.open) {
            closeModal();
            return;
        }
        state.open = true;
        if (state.tab === "servers") {
            state.serverDraft = "";
            sendRpc({ cmd: "refresh_servers" });
        }
        if (isHudRoot) {
            if (!isEscapeMenuOpen()) {
                state.openedEscapeMenu = true;
                state.openGraceUntil = Date.now() + 600;
                try {
                    $.DispatchEvent("CitadelToggleEscapeMenu");
                } catch (e) {}
            } else {
                state.openedEscapeMenu = false;
                state.openGraceUntil = 0;
            }
        } else {
            state.openedEscapeMenu = false;
            state.openGraceUntil = 0;
        }
        overlay.visible = true;
        triggerBtn.visible = false;
        try { modal.SetFocus(); } catch (e2) {}
        $.Schedule(0.05, function () {
            if (state.open) {
                try { modal.SetFocus(); } catch (e3) {}
            }
        });
        if (!state.heroesRefreshedOnce) {
            state.heroesRefreshedOnce = true;
            sendRpc({ cmd: "refresh_heroes" });
        }
        renderAll(true);
    }

    if (isHudRoot) {
        (function syncHudTrigger() {
            if (!isValid(uiRoot)) return;
            var escOpen = isEscapeMenuOpen();
            if (state.open) {
                triggerBtn.visible = false;
                if (!escOpen && Date.now() >= state.openGraceUntil) {
                    state.openedEscapeMenu = false;
                    closeModal();
                }
            } else {
                triggerBtn.visible = escOpen;
            }
            $.Schedule(0.15, syncHudTrigger);
        })();
    }

    root.__skinmod_installed = true;
    root.__skinmod_update = onUpdate;
    root.__skinmod_toggle = onToggle;
    rootScope.__skinmod_update = onUpdate;
    rootScope.__skinmod_toggle = onToggle;
})(typeof globalThis !== "undefined" ? globalThis : this);
)SKINMOD_JS";

inline std::string Script() {
    std::string out;
    out.reserve(sizeof(kScriptPart1) +
                sizeof(kScriptPart2) +
                sizeof(kScriptPart3) +
                sizeof(kScriptPart4) +
                sizeof(kScriptPart5) +
                sizeof(kScriptPart6));
    out.append(kScriptPart1);
    out.append(kScriptPart2);
    out.append(kScriptPart3);
    out.append(kScriptPart4);
    out.append(kScriptPart5);
    out.append(kScriptPart6);
    return out;
}

} // namespace UiBundle
