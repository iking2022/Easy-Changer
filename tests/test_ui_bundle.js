"use strict";

// Exercise the exact concatenated JS emitted by the C++ build, without a game process.
const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const vm = require("node:vm");
const source = execFileSync(process.argv[2], ["--print-bundle"], { encoding: "utf8" });
execFileSync(process.execPath, ["--check"], { input: source });

class Panel {
    constructor(id) {
        this.id = id;
        this.children = [];
        this.style = {};
        this.events = {};
        this.classes = new Set();
    }
    BHasClass(name) { return this.classes.has(name); }
    SetPanelEvent(name, fn) { this.events[name] = fn; }
    SetImage(uri) { this.image = uri; }
    SetFocus() {}
    SetAttributeString() {}
    RemoveAndDeleteChildren() { this.children = []; }
    tree() { return [this, ...this.children.flatMap(child => child.tree())]; }
    FindChildTraverse(id) { return this.tree().find(panel => panel.id === id); }
}

function mount(host) {
    const root = new Panel(host);
    const messages = [], events = [], timers = [];
    const $ = {
        GetContextPanel: () => root,
        RegisterEventHandler(name, panel, callback) { panel.events[name] = callback; },
        CreatePanel(type, parent, id) {
            const child = new Panel(id);
            parent.children.push(child);
            return child;
        },
        Msg(text) {
            const prefix = "__SKINMOD_RPC__";
            if (text.startsWith(prefix)) messages.push(JSON.parse(text.slice(prefix.length)));
        },
        Schedule(delay, fn) { timers.push({ delay, fn }); },
        DispatchEvent(name) { events.push(name); }
    };
    const context = vm.createContext({ $ });
    vm.runInContext(source, context);
    vm.runInContext(source, context);
    assert.equal(root.children.length, 1, "remount must not duplicate controls");
    const get = id => root.FindChildTraverse(id);
    return {
        root, get, messages, events,
        click: id => get(id).events.onactivate(),
        update: snap => root.__skinmod_update(JSON.stringify(snap)),
        tick(delay) {
            // Only drain callbacks present at the start of this tick.
            for (const timer of timers.splice(0)) {
                if (timer.delay === delay) timer.fn();
                else timers.push(timer);
            }
        }
    };
}

const snap = {
    heroes: [{ id: 11, name: "First" }, { id: 22, name: "Second" }],
    hero: 11, page: 2, total: 60, hasMore: true,
    mods: [{ id: 33, name: "Skin", files: [{ id: 44, name: "Skin.zip" }], imageVtexes: [""] }],
    downloads: [{ mod: 33, file: 44, category: 11, name: "Skin", variants: [{ name: "Default" }] }],
    choices: {}
};

{
    const { click, update, get, root, messages, tick } = mount("CitadelDashboardRoot");
    const catalog = {
        atlasReady: true, enabled: true, hotkey: 117,
        heroes: [
            { id: 33307, name: "Bebop", count: 92 },
            { id: 33306, name: "Abrams", count: 150, iconVtex: "s2r://panorama/images/skinmod/previews/hero_33306.vtex" },
            { id: 42673, name: "Apollo", count: 188 }
        ],
        hero: 33306, page: 1, total: 0, mods: [], downloads: [], choices: {}
    };
    update(catalog);
    assert.ok(get("SkinModTriggerBtn").tree().some(p => p.text === "easychanger [F6]"));
    click("SkinModTriggerBtn");
    assert.equal(get("SkinModBrand").text, "easychanger");
    const close = get("SkinModCloseBtn");
    close.tree().find(p => p.image).events.ImageFailedLoad();
    assert.ok(close.tree().some(p => p.visible && p.text === "×"));
    click("SkinModEnabledBtn");
    assert.deepEqual(messages.at(-1), { cmd: "set_enabled", enabled: false });

    const heroIds = () => root.tree().filter(p => /^SkinModHero_\d+$/.test(p.id)).map(p => p.id);
    const abrams = "SkinModHero_33306", apollo = "SkinModHero_42673", bebop = "SkinModHero_33307";
    assert.deepEqual(heroIds(), [abrams, apollo, bebop]);
    click("SkinModHeroSort");
    assert.deepEqual(heroIds(), [bebop, apollo, abrams]);
    click("SkinModHeroSort");
    assert.deepEqual(heroIds(), [apollo, abrams, bebop]);
    const filter = get("SkinModHeroFilter");
    filter.text = "aB";
    filter.events.ontextentrychange();
    assert.deepEqual(heroIds(), [abrams]);
    const portrait = get(abrams).tree().find(p => p.image === "s2r://panorama/images/easychanger/tile_0.vtex");
    assert.ok(portrait);
    portrait.events.ImageFailedLoad();
    assert.equal(portrait.image, catalog.heroes[1].iconVtex);
    assert.equal(portrait.visible, true);
    portrait.events.ImageFailedLoad();
    assert.ok(get(abrams).tree().some(p => p.visible && p.text === "AB"));
    click(abrams);
    assert.equal(messages.at(-1).cmd, "browse");
    assert.equal(messages.at(-1).category, 33306);

    // Replay a cached GameBanana result. Only the server's entries may become skin cards.
    const cardIds = () => root.tree().filter(p => /^SkinModCard_/.test(p.id)).map(p => p.id);
    assert.deepEqual(cardIds(), []);
    const mod = {
        id: 605150, name: "Coatless Abrams (Updated Feb 2026)", url: "https://gamebanana.com/mods/605150",
        files: [{ id: 1628591, name: "coatless_abrams_feb_26.zip" }],
        thumbnailVtex: "s2r://panorama/images/skinmod/previews/thumb_605150.vtex"
    };
    const results = { ...catalog, total: 1, mods: [mod] };
    update(results);
    assert.equal(get("SkinModDetailPane").visible, false);
    assert.equal(get("SkinModDetailPane").children.length, 0);
    assert.deepEqual(cardIds(), ["SkinModCard_605150"]);
    assert.ok(get("SkinModCard_605150").tree().some(p => p.image === mod.thumbnailVtex));
    click("SkinModCard_605150");
    assert.equal(get("SkinModDetailPane").visible, true);
    // Disabling replacement must not prevent downloading or hide its progress.
    update({ ...results, enabled: false });
    const track = get("SkinModDownloadTrack");
    const fill = get("SkinModDownloadFill");
    const status = get("SkinModStatus");
    assert.equal(track.visible, false);
    click("SkinModDownloadBtn");
    assert.deepEqual(messages.at(-1), { cmd: "download", mod: mod.id, file: 1628591 });
    const transfer = { ...results, enabled: false, working: true, status: "Downloading " + mod.name };
    update({ ...transfer, downloadTotal: 4194304, downloadBytes: 0 });
    assert.equal(track.visible, true);
    assert.equal(fill.style.width, "0%");
    assert.equal(get("SkinModDownloadBtn").enabled, false);
    update({ ...transfer, downloadTotal: 4194304, downloadBytes: 1048576, progress: 0.25 });
    assert.equal(fill.style.width, "25%");
    assert.match(status.text, /25% · 1\.0 МБ из 4\.0 МБ/);
    update({ ...transfer, status: "Retrying download" });
    assert.match(status.text, /Повторная попытка/);
    update({ ...transfer, downloadTotal: 0, downloadBytes: 131072 });
    assert.equal(track.visible, true);
    assert.match(status.text, /128 КБ/);
    assert.doesNotMatch(status.text, /%/);
    update({ ...transfer, progress: 0.5 });
    tick(0.05);
    assert.equal(fill.style.marginLeft, "0%", "indeterminate animation must stop when progress is known");
    assert.equal(fill.style.width, "50%");
    update({ ...results, working: false, error: "Download interrupted" });
    assert.equal(track.visible, false);
    assert.equal(status.text, "Download interrupted");
    assert.equal(get("SkinModDownloadBtn").enabled, true);
    click("SkinModDownloadBtn");
    update({ ...transfer, progress: 1, status: "Preparing skin resources" });
    assert.equal(track.visible, true);
    assert.equal(fill.style.width, "100%");
    assert.match(status.text, /Подготовка файлов/);
    update({ ...results, enabled: false, status: "Downloaded; choose a variant and Apply", downloads: [{
        category: 33306, mod: mod.id, file: 1628591, name: mod.name, variants: [{ name: "Default" }]
    }] });
    assert.equal(track.visible, false);
    assert.match(status.text, /Скин скачан/);
    click("SkinModApplyBtn");
    assert.deepEqual(messages.at(-1), { cmd: "select", category: 33306, mod: mod.id, file: 1628591, variant: 0 });

    // Reopening a multi-file mod should show the downloaded archive, even with icons listed first.
    const multi = { ...results, mods: [{ ...mod, files: [{ id: 81, name: "icons.zip" }, ...mod.files] }],
        downloads: [{ category: 33306, mod: mod.id, file: 1628591, name: mod.name, variants: [{ name: "Default" }] }] };
    update(multi);
    click("SkinModCard_605150");
    assert.ok(get("SkinModFileSelector").tree().some(p => p.text && p.text.includes("coatless_abrams_feb_26.zip")));
    assert.ok(get("SkinModApplyBtn"));
    click("SkinModFileSelector");
    get("SkinModDetailPane").tree().find(p => p.__label && p.__label.text === "icons.zip").events.onactivate();
    click("SkinModDownloadBtn");
    assert.deepEqual(messages.at(-1), { cmd: "download", mod: mod.id, file: 81 });

    click("SkinModTabInstalled");
    const box = get("SkinModHeroFilterBox");
    assert.equal(box.visible, true);
    assert.ok(parseInt(box.style.width) >= 210 && parseInt(box.style.minWidth) >= 210);
    assert.ok(box.tree().some(p => p.visible && p.text === "Поиск по герою или скину"));
    update({ ...catalog, downloads: [
        { category: 33306, mod: mod.id, file: 1628591, name: "Coatless", variants: [] },
        { category: 33307, mod: 77, file: 78, name: "Other", variants: [] }
    ] });
    for (const query of ["abrams", "COATLESS", ""]) {
        filter.text = query;
        filter.events.ontextentrychange();
        const rows = get("SkinModInstalledView").tree();
        assert.ok(rows.some(p => p.text === "Coatless"));
        assert.equal(rows.some(p => p.text === "Other"), !query);
    }
}

{
    const { click, update, get, messages, tick } = mount("CitadelDashboardRoot");
    update(snap);
    assert.equal(get("SkinModHero_11"), undefined, "closed modal must defer card creation");
    click("SkinModTriggerBtn");
    const icon = "s2r://panorama/images/skinmod/previews/hero_11.vtex";
    update({ ...snap, heroes: [{ id: 11, name: "Renamed", count: 7, iconVtex: icon }, snap.heroes[1]] });
    assert.ok(get("SkinModHero_11").tree().some(p => p.text === "7 скинов"));
    assert.ok(get("SkinModHero_11").tree().some(p => p.visible && p.image === icon));
    click("SkinModHero_11");
    click("SkinModCard_33");
    assert.ok(get("SkinModApplyBtn"));
    const preview = "s2r://panorama/images/skinmod/previews/thumb_33.vtex";
    update({ ...snap, mods: [{ ...snap.mods[0], thumbnailVtex: preview }] });
    assert.ok(get("SkinModDetailPane").tree().some(p => p.image === preview));
    const card = get("SkinModCard_33");
    const thumb = card.tree().find(p => p.image === preview);
    assert.equal(thumb.visible, true);
    thumb.events.ImageFailedLoad();
    assert.equal(thumb.visible, false);
    assert.ok(card.tree().some(p => p.visible && p.text === "Превью недоступно"));
    const shot = "s2r://panorama/images/skinmod/previews/mod_33_0.vtex";
    update({ ...snap, mods: [{ ...snap.mods[0], thumbnailVtex: preview, imageVtexes: [shot] }] });
    assert.ok(get("SkinModDetailPane").tree().some(p => p.visible && p.image === shot));

    const search = get("SkinModSearchInput");
    search.text = "я".repeat(126) + "😀";
    search.events.ontextentrychange();
    tick(0.45);
    assert.equal(messages.at(-1).search, search.text);
    search.text = "я".repeat(127) + "😀";
    search.events.ontextentrychange();
    click("SkinModNextPageBtn");
    const count = messages.length;
    tick(0.45);
    assert.equal(messages.length, count, "pending search must not reset pagination");
    assert.equal(messages.at(-1).page, 3);
    assert.equal(messages.at(-1).search, "я".repeat(127));

    const oldApply = get("SkinModApplyBtn").events.onactivate;
    search.events.ontextentrychange();
    click("SkinModBackHeroesBtn");
    click("SkinModHero_22");
    const pending = messages.length;
    oldApply();
    tick(0.45);
    assert.equal(messages.length, pending);
    assert.equal(get("SkinModCard_33"), undefined);
    assert.equal(get("SkinModApplyBtn"), undefined);
    assert.equal(get("SkinModNextPageBtn").enabled, false);
    assert.equal(get("SkinModPrevPageBtn").enabled, false);
    click("SkinModReloadCatalogBtn");
    assert.equal(messages.at(-1).category, 22);
    update({ ...snap, hero: 22, mods: [{ id: 55, name: "Other" }] });
    assert.ok(get("SkinModCard_55"));

    update({ ...snap, choices: { 22: { mod: 33, file: 44, variant: 0 } } });
    click("SkinModTabInstalled");
    const reset = get("SkinModInstalledView").tree().filter(p => p.__label?.text === "Снять");
    reset.at(-1).events.onactivate();
    assert.deepEqual(messages.at(-1), { cmd: "clear_hero", category: 22 });

    const countBefore = messages.length;
    click("SkinModClearCache");
    assert.ok(get("SkinModConfirmCache").visible);
    click("SkinModCancelCache");
    assert.equal(messages.length, countBefore);
    update({ ...snap, working: true });
    click("SkinModClearCache");
    assert.equal(get("SkinModConfirmCache").visible, false);
    update(snap);
    click("SkinModClearCache");
    click("SkinModConfirmCache");
    assert.deepEqual(messages.at(-1), { cmd: "clear_cache" });
    update({ ...snap, clearingCache: true });
    assert.equal(get("SkinModStatus").text, "Очистка кэша…");
    assert.equal(get("SkinModClearCache").enabled, false);
    update({ ...snap, enabled: false, cacheReport: "Кэш уже пуст" });
    assert.equal(get("SkinModStatus").text, "Кэш уже пуст");

    const sky = "s2r://panorama/images/skinmod/previews/mod_600744_0.vtex";
    update({ ...snap, skies: { items: [{ pak: 1, name: "Sky", previewVtex: sky }] } });
    click("SkinModTabSkies");
    assert.ok(get("SkinModSky_1").tree().some(p => p.visible && p.image === sky));
}

{
    const { root, click, update, get, messages, events, tick } = mount("CitadelHudRoot");
    update(snap);
    assert.equal(get("SkinModTriggerBtn").visible, false);
    root.classes.add("ShowEscapeMenu");
    tick(0.15);
    assert.equal(get("SkinModTriggerBtn").visible, true);
    click("SkinModTriggerBtn");
    click("SkinModHero_11");
    get("SkinModSearchInput").events.ontextentrychange();
    root.classes.clear();
    tick(0.15);
    assert.equal(get("SkinModOverlay").visible, false);
    assert.equal(messages.at(-1).cmd, "close");
    assert.deepEqual(events, []);
    root.__skinmod_toggle();
    assert.deepEqual(events, ["CitadelToggleEscapeMenu"]);
    root.classes.add("ShowEscapeMenu");
    tick(0.45);
    assert.equal(messages.at(-1).cmd, "close", "old search must not run after reopening");
    click("SkinModCloseBtn");
    tick(0.03);
    assert.deepEqual(events, ["CitadelToggleEscapeMenu", "CitadelToggleEscapeMenu"]);
}
