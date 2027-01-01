// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2023-2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: WASM JavaScript bridge - keyboard, machine loading, file I/O

"use strict";

// ============================================================================
// EmuKey constants (matching Qt::Key values used by the emulator core)
// ============================================================================

const EmuKey = {
    Space:        0x20,
    Key_0:        0x30,  Key_1: 0x31, Key_2: 0x32, Key_3: 0x33, Key_4: 0x34,
    Key_5:        0x35,  Key_6: 0x36, Key_7: 0x37, Key_8: 0x38, Key_9: 0x39,
    Key_A:        0x41,  Key_B: 0x42, Key_C: 0x43, Key_D: 0x44, Key_E: 0x45,
    Key_F:        0x46,  Key_G: 0x47, Key_H: 0x48, Key_I: 0x49, Key_J: 0x4a,
    Key_K:        0x4b,  Key_L: 0x4c, Key_M: 0x4d, Key_N: 0x4e, Key_O: 0x4f,
    Key_P:        0x50,  Key_Q: 0x51, Key_R: 0x52, Key_S: 0x53, Key_T: 0x54,
    Key_U:        0x55,  Key_V: 0x56, Key_W: 0x57, Key_X: 0x58, Key_Y: 0x59,
    Key_Z:        0x5a,
    Exclam:       0x21, QuoteDbl: 0x22, NumberSign: 0x23, Dollar: 0x24,
    Percent:      0x25, Ampersand: 0x26, Apostrophe: 0x27,
    ParenLeft:    0x28, ParenRight: 0x29, Asterisk: 0x2a, Plus: 0x2b,
    Comma:        0x2c, Minus: 0x2d, Period: 0x2e, Slash: 0x2f,
    Colon:        0x3a, Semicolon: 0x3b, Less: 0x3c, Equal: 0x3d,
    Greater:      0x3e, Question: 0x3f, At: 0x40,
    BracketLeft:  0x5b, Backslash: 0x5c, BracketRight: 0x5d,
    AsciiCircum:  0x5e, Underscore: 0x5f, QuoteLeft: 0x60,
    BraceLeft:    0x7b, Bar: 0x7c, BraceRight: 0x7d, AsciiTilde: 0x7e,
    // Non-ASCII keys
    Escape:       0x01000000,
    Tab:          0x01000001,
    Backspace:    0x01000003,
    Return:       0x01000004,
    Enter:        0x01000005,
    Insert:       0x01000006,
    Delete:       0x01000007,
    Home:         0x01000010,
    End:          0x01000011,
    Left:         0x01000012,
    Up:           0x01000013,
    Right:        0x01000014,
    Down:         0x01000015,
    PageUp:       0x01000016,
    PageDown:     0x01000017,
    Shift:        0x01000020,
    Control:      0x01000021,
    Alt:          0x01000023,
    CapsLock:     0x01000024,
    NumLock:      0x01000025,
    ScrollLock:   0x01000026,
    F1:           0x01000030, F2: 0x01000031, F3: 0x01000032, F4: 0x01000033,
    F5:           0x01000034, F6: 0x01000035, F7: 0x01000036, F8: 0x01000037,
    F9:           0x01000038, F10: 0x01000039, F11: 0x0100003a, F12: 0x0100003b,
    Pause:        0x01000008,
    Cancel:       0x01020001,
};

const EmuModifier = {
    NoModifier:      0x00000000,
    ShiftModifier:   0x02000000,
    ControlModifier: 0x04000000,
    AltModifier:     0x08000000,
};

// A key of the numeric keypad (Qt::KeypadModifier)
const KEYPAD = 0x20000000;

// Map KeyboardEvent.code to EmuKey values
const CODE_TO_EMUKEY = {
    "Escape":       EmuKey.Escape,
    "Tab":          EmuKey.Tab,
    "Backspace":    EmuKey.Backspace,
    "Enter":        EmuKey.Return,
    "NumpadEnter":  EmuKey.Enter,
    "Insert":       EmuKey.Insert,
    "Delete":       EmuKey.Delete,
    "Home":         EmuKey.Home,
    "End":          EmuKey.End,
    "ArrowLeft":    EmuKey.Left,
    "ArrowUp":      EmuKey.Up,
    "ArrowRight":   EmuKey.Right,
    "ArrowDown":    EmuKey.Down,
    "PageUp":       EmuKey.PageUp,
    "PageDown":     EmuKey.PageDown,
    "ShiftLeft":    EmuKey.Shift,
    "ShiftRight":   EmuKey.Shift,
    "ControlLeft":  EmuKey.Control,
    "ControlRight": EmuKey.Control,
    "AltLeft":      EmuKey.Alt,
    "AltRight":     EmuKey.Alt,
    "CapsLock":     EmuKey.CapsLock,
    "NumLock":      EmuKey.NumLock,
    "ScrollLock":   EmuKey.ScrollLock,
    "F1":           EmuKey.F1,   "F2":  EmuKey.F2,  "F3":  EmuKey.F3,  "F4":  EmuKey.F4,
    "F5":           EmuKey.F5,   "F6":  EmuKey.F6,  "F7":  EmuKey.F7,  "F8":  EmuKey.F8,
    "F9":           EmuKey.F9,   "F10": EmuKey.F10,  "F11": EmuKey.F11,  "F12": EmuKey.F12,
    "Space":        EmuKey.Space,
    "Minus":        EmuKey.Minus,
    "Equal":        EmuKey.Equal,
    "BracketLeft":  EmuKey.BracketLeft,
    "BracketRight": EmuKey.BracketRight,
    "Backslash":    EmuKey.Backslash,
    "Semicolon":    EmuKey.Semicolon,
    "Quote":        EmuKey.Apostrophe,
    "Backquote":    EmuKey.QuoteLeft,
    "Comma":        EmuKey.Comma,
    "Period":       EmuKey.Period,
    "Slash":        EmuKey.Slash,
    // Letter keys
    "KeyA": EmuKey.Key_A, "KeyB": EmuKey.Key_B, "KeyC": EmuKey.Key_C,
    "KeyD": EmuKey.Key_D, "KeyE": EmuKey.Key_E, "KeyF": EmuKey.Key_F,
    "KeyG": EmuKey.Key_G, "KeyH": EmuKey.Key_H, "KeyI": EmuKey.Key_I,
    "KeyJ": EmuKey.Key_J, "KeyK": EmuKey.Key_K, "KeyL": EmuKey.Key_L,
    "KeyM": EmuKey.Key_M, "KeyN": EmuKey.Key_N, "KeyO": EmuKey.Key_O,
    "KeyP": EmuKey.Key_P, "KeyQ": EmuKey.Key_Q, "KeyR": EmuKey.Key_R,
    "KeyS": EmuKey.Key_S, "KeyT": EmuKey.Key_T, "KeyU": EmuKey.Key_U,
    "KeyV": EmuKey.Key_V, "KeyW": EmuKey.Key_W, "KeyX": EmuKey.Key_X,
    "KeyY": EmuKey.Key_Y, "KeyZ": EmuKey.Key_Z,
    // Digit keys
    "Digit0": EmuKey.Key_0, "Digit1": EmuKey.Key_1, "Digit2": EmuKey.Key_2,
    "Digit3": EmuKey.Key_3, "Digit4": EmuKey.Key_4, "Digit5": EmuKey.Key_5,
    "Digit6": EmuKey.Key_6, "Digit7": EmuKey.Key_7, "Digit8": EmuKey.Key_8,
    "Digit9": EmuKey.Key_9,
    // Numpad: the digit or sign with the keypad bit (EmuKey::Keypad of the
    // core), which drops it for every machine but one with a keypad of its own
    "Numpad0": EmuKey.Key_0 | KEYPAD, "Numpad1": EmuKey.Key_1 | KEYPAD, "Numpad2": EmuKey.Key_2 | KEYPAD,
    "Numpad3": EmuKey.Key_3 | KEYPAD, "Numpad4": EmuKey.Key_4 | KEYPAD, "Numpad5": EmuKey.Key_5 | KEYPAD,
    "Numpad6": EmuKey.Key_6 | KEYPAD, "Numpad7": EmuKey.Key_7 | KEYPAD, "Numpad8": EmuKey.Key_8 | KEYPAD,
    "Numpad9": EmuKey.Key_9 | KEYPAD,
    "NumpadMultiply":  EmuKey.Asterisk | KEYPAD,
    "NumpadAdd":       EmuKey.Plus | KEYPAD,
    "NumpadSubtract":  EmuKey.Minus | KEYPAD,
    "NumpadDecimal":   EmuKey.Period | KEYPAD,
    "NumpadDivide":    EmuKey.Slash | KEYPAD,
    "NumpadEqual":     EmuKey.Equal | KEYPAD,
    "NumpadComma":     EmuKey.Period | KEYPAD,
    "Pause":           EmuKey.Pause,
};

// With Ctrl (Cmd on a Mac) these zoom the page, and the machine never sees
// them: the screen fits the window, so the zoom is the only way left to make
// the side columns smaller on a small display.
const ZOOM_KEYS = new Set(["Minus", "Equal", "Digit0", "NumpadAdd", "NumpadSubtract", "Numpad0"]);

// US symbols for physical positions. Host text, Caps Lock and AltGr do not
// select the key sent to the machine.
const SHIFTED_CODES = {
    Digit1: "!", Digit2: "@", Digit3: "#", Digit4: "$", Digit5: "%",
    Digit6: "^", Digit7: "&", Digit8: "*", Digit9: "(", Digit0: ")",
    Minus: "_", Equal: "+", BracketLeft: "{", BracketRight: "}",
    Backslash: "|", IntlBackslash: "|", Semicolon: ":", Quote: '"',
    Backquote: "~", Comma: "<", Period: ">", Slash: "?",
};
CODE_TO_EMUKEY.IntlBackslash = EmuKey.Backslash;

// ============================================================================
// Settings
// ============================================================================
//
// Kept in the browser, per site. Storage may be unavailable altogether (a
// private window, blocked site data), and then the page simply starts with its
// defaults every time.

const settings = {
    get(key, def) {
        try {
            const value = localStorage.getItem("ecat3." + key);
            return value === null ? def : value;
        } catch (e) {
            return def;
        }
    },
    set(key, value) {
        try {
            localStorage.setItem("ecat3." + key, String(value));
        } catch (e) {
            // Not remembered, nothing else is lost
        }
    },
    // A setting taken away goes back to the default of the page: that is how
    // the keyboard is put back to the size that follows the screen
    remove(key) {
        try {
            localStorage.removeItem("ecat3." + key);
        } catch (e) {
            // Nothing was kept there in the first place
        }
    },
};

function clamp(value, lo, hi) {
    return Math.min(hi, Math.max(lo, value));
}

// ============================================================================
// Page address
// ============================================================================
//
// index.html?machine=Agat-7&kbd=1&scale=250&kbdscale=120 opens the page in that
// state, aspect=, filter=, blend=1 (or 0) and persist=0..2 (or off, short,
// long) set the screen the way the Screen block does, lang=ru (en, bg) the
// language of the page, and blocks=machine,-screen says which of the folding blocks are open.
// index.html?load=https://host/game.ext.zip starts a machine that is not in
// this build at all: the page downloads that configuration extension and runs
// it, see startUrlMachine().
// index.html?platform=БК0010&load=https://host/1373-terra1.zip runs a program
// the way a catalog of software asks for it: the platform names the machine
// and the launch script (launch/platforms.cfg), load= the program - a .bin,
// a disk image .bkd or .img, or an archive holding one. There is no machine= then; see startPlatform().
// It holds for this visit only: nothing read from the address goes into
// the saved settings, so following somebody else's link leaves one's own
// choices as they were. A machine picked or a slider moved by hand is saved as
// usual. The link button next to the title builds such an address from what is
// on the screen.

const urlParams = readUrlParams();
const mcpMode = urlParams.mcp;
const embedMode = urlParams.embed;
// Also apply the layout when a site's CSP blocks the early inline script.
if (embedMode) document.documentElement.classList.add("embed");

function readUrlParams() {
    const q = new URLSearchParams(location.search);
    const number = (name) => {
        const value = parseInt(q.get(name), 10);
        return isNaN(value) ? null : value;
    };
    const kbd = q.get("kbd");
    const flag = (name) => {
        const value = (q.get(name) || "").trim();
        if (/^(1|true|yes|on)$/i.test(value)) return true;
        if (/^(0|false|no|off)$/i.test(value)) return false;
        return null;
    };
    // A name in any case: a catalog may write PLATFORM=, as the emulator of
    // bk-catalog takes it
    const anyCase = (name) => {
        for (const [key, value] of q) if (key.toLowerCase() === name) return value;
        return null;
    };
    return {
        mcp:      q.get("mcp") === "1",
        embed:    q.get("embed") === "1",
        machine:  q.get("machine") || null,
        // A configuration extension to download and start, by its own address;
        // with platform= the program to run
        load:     q.get("load") || null,
        // The platform of a program, as a catalog names it: "БК0010", "bk10"
        platform: (anyCase("platform") || "").trim() || null,
        keyboard: kbd !== null && !/^(0|false|no|off)$/i.test(kbd),
        scale:    number("scale"),
        // "auto" follows the width of the screen, like a size never picked
        kbdScale: /^auto$/i.test(q.get("kbdscale") || "") ? "auto" : number("kbdscale"),
        aspect:   aspectId(q.get("aspect") || ""),
        filter:   filterId(q.get("filter") || ""),
        // Screen > Blend frames: null when the address says nothing
        blend:    flag("blend"),
        // Screen > Persistence, "0".."2": null when the address says nothing
        persist:  persistenceId(q.get("persist") || ""),
        // Checked against I18N by detectLanguage(): that table comes later
        lang:     (q.get("lang") || "").trim().toLowerCase() || null,
        blocks:   blockStates(q.get("blocks") || ""),
    };
}

// blocks=machine,-screen,fdd0: a name on its own is an open block, a name with
// a minus in front a folded one. The names are those of data-block in
// shell.html plus the device name of a drive or a tape block - the six of
// the page (machine, screen, settings, file, keyboard, options) are
// therefore reserved. A block the address says nothing about is left to the
// choice saved in this browser
function blockStates(text) {
    const map = new Map();
    for (const item of text.split(",")) {
        const entry = item.trim();
        const name = entry.replace(/^-/, "");
        if (name) map.set(name, entry.startsWith("-"));
    }
    return map;
}

// The filtering modes of the screen: none, linear, sharp, picture tube
function filterId(text) {
    const id = text.trim().toLowerCase();
    return ["none", "linear", "sharp", "crt"].includes(id) ? id : null;
}

// The persistence of the phosphor, as the list offers them: 0 off, 1 short,
// 2 long; the address takes the numbers or the words
function persistenceId(text) {
    const id = text.trim().toLowerCase();
    const i = ["off", "short", "long"].indexOf(id);
    if (i >= 0) return String(i);
    return ["0", "1", "2"].includes(id) ? id : null;
}

// The aspect modes of the screen, as the list offers them: 4:3, a square
// screen, square pixels. The address takes aspect=4x3 or 4:3, square, 1x1 or
// 1:1; anything else - the 4:3* of an earlier version too - is ignored. The
// list lives inside: readUrlParams() calls this before a constant further
// down the file would exist
function aspectId(text) {
    const id = text.trim().toLowerCase().replace(":", "x");
    return ["4x3", "square", "1x1"].includes(id) ? id : null;
}

// The ending of a machine file: a configuration, an extension of one, or a
// saved state, which carries a whole machine inside itself
const MACHINE_SUFFIX = /\.(cfg|ext|ext\.zip|ecats|ecats\.zip)$/i;

// Of those, the ones a machine file may carry when it comes from outside this
// build: a configuration extension, whose base machine the build completes,
// and a saved state, which needs nothing at all. A plain .cfg is not among
// them - it names ROMs that only its own bundle holds. A file of this kind is
// started as a machine wherever it turns up: a load= address, or the button
// that opens a file of this computer
const OUTSIDE_MACHINE_EXTS = [".ext", ".ext.zip", ".ecats", ".ecats.zip"];
const OUTSIDE_MACHINE_SUFFIX = /\.(ext|ext\.zip|ecats|ecats\.zip)$/i;

// A machine by its id in machines.json or by the name of its configuration
// file, with or without .cfg, in any case
function findMachine(machines, name) {
    const want = name.toLowerCase().replace(MACHINE_SUFFIX, "");
    const base = (m) => (m.cfg_path || "").split("/").pop().toLowerCase().replace(MACHINE_SUFFIX, "");
    return machines.find((m) => m.id === name)
        || machines.find((m) => m.id.toLowerCase() === want)
        || machines.find((m) => base(m) === want)
        || null;
}

// The name of the machine file a load= address points at: the last part of the
// path, and only an extension or a saved state - every format of the core is
// picked by extension, and the name becomes a file of the emulator's own
// filesystem. A plain .cfg is not among them: it names ROMs that only its own
// bundle holds, while these two carry, or can find, everything they need
function urlMachineFile(url) {
    let name = "";
    try {
        name = decodeURIComponent(new URL(url, location.href).pathname.split("/").pop() || "");
    } catch (e) {
        return "";
    }
    return /^[^\\/:*?"<>|]+$/.test(name) && OUTSIDE_MACHINE_SUFFIX.test(name) ? name : "";
}

// The address that opens the page the way it looks now
function currentPageUrl() {
    const q = new URLSearchParams();
    // A machine downloaded by the address keeps the address it came from:
    // there is nothing in this build to name it by. A program run by its
    // platform is given again the same way, platform and program
    if (currentPlatform) {
        q.set("platform", currentPlatform.platform);
        q.set("load", currentPlatform.url);
    }
    else if (currentLoadUrl) q.set("load", currentLoadUrl);
    else if (currentMachine) q.set("machine", currentMachine.id);
    q.set("scale", screenScale);
    q.set("aspect", aspectMode());
    q.set("filter", filterMode());
    q.set("blend", blendOn() ? "1" : "0");
    q.set("persist", persistenceMode());
    // The language only when the address named one: a link passed on would
    // otherwise force the sender's language over the reader's own choice
    if (urlParams.lang && I18N[urlParams.lang]) q.set("lang", lang);
    // Only a machine with a drawing has a keyboard to speak of
    if (kbdBaseWidth > 0) {
        if (!document.getElementById("kbd-panel").hidden) q.set("kbd", "1");
        const chosen = kbdScaleChosen();
        q.set("kbdscale", chosen === null ? "auto" : chosen);
    }
    // Folded or not, for every block on the screen - those of the page and
    // those built for this machine alike
    const blocks = visibleBlocks().map((b) => (b.body.hidden ? "-" : "") + b.urlName);
    if (blocks.length) q.set("blocks", blocks.join(","));
    // A comma is allowed in a query string and keeps the address readable;
    // URLSearchParams escapes it all the same
    return location.origin + location.pathname + "?" + q.toString().replace(/%2C/g, ",");
}

async function copyText(text) {
    try {
        await navigator.clipboard.writeText(text);
        return true;
    } catch (e) {
        // No clipboard API or no permission for it: the old way, a selection
        const area = element("textarea", "", document.body);
        area.value = text;
        area.style.position = "fixed";
        area.style.opacity = "0";
        area.select();
        let ok = false;
        try { ok = document.execCommand("copy"); } catch (e2) { ok = false; }
        area.remove();
        return ok;
    }
}

function setupLinkButton() {
    const button = document.getElementById("btn-link");
    let timer = null;
    button.addEventListener("click", async () => {
        // A focused button would take Space and Enter away from the machine
        button.blur();
        const url = currentPageUrl();
        if (await copyText(url)) {
            setStatus("stLinkCopied", "success");
            // A check mark for a moment says that it worked
            button.classList.add("copied");
            clearTimeout(timer);
            timer = setTimeout(() => button.classList.remove("copied"), 1500);
        } else {
            setStatus("stLinkFailed", "error", url);
        }
    });
}

// A control that kept the focus would keep the typing away from the machine:
// the key handler leaves inputs and selects alone
function releaseFocus(el) {
    el.addEventListener("change", () => el.blur());
}

// A slider paints its filled part from --fill: WebKit draws none of its own,
// so the position of the thumb is handed to the stylesheet. Every change by
// hand comes through the listener below, a change from the script calls this
function paintRange(el) {
    const min = parseFloat(el.min) || 0;
    const max = el.max === "" ? 100 : parseFloat(el.max);
    const pct = max > min ? (parseFloat(el.value) - min) / (max - min) * 100 : 0;
    el.style.setProperty("--fill", pct + "%");
}

document.addEventListener("input", (e) => {
    if (e.target.type === "range") paintRange(e.target);
});

function element(tag, className, parent) {
    const el = document.createElement(tag);
    if (className) el.className = className;
    if (parent) parent.appendChild(el);
    return el;
}

// Hands bytes to the browser as a download
function downloadFile(fileName, data) {
    const url = URL.createObjectURL(new Blob([data], { type: "application/octet-stream" }));
    const a = element("a", "", document.body);
    a.href = url;
    a.download = fileName;
    a.click();
    a.remove();
    // Not revoked at once: a browser may start the download after click() returns
    setTimeout(() => URL.revokeObjectURL(url), 10000);
}

// ============================================================================
// Interface language
// ============================================================================

const I18N = {
    en: {
        title:              "eCat3 - Retro Computer Emulator",
        machinesLoading:    "Loading machines...",
        selectMachine:      "-- Select a machine --",
        power:              "Power",
        powerTitle:         "Cold reset (power cycle)",
        reset:              "Reset",
        resetTitle:         "Warm reset",
        scale:              "Scale",
        screenFormat:       "Format",
        volume:             "Volume",
        sampleRate:         "Sample rate",
        sampleRateTitle:    "The rate the sound card is opened at, for every machine. Auto leaves it to the machine: 22050 Hz, 44100 Hz with a synthesizer or a DAC. Everything above half of it is lost",
        sampleRateAuto:     "Auto",
        rate22050:          "22050 Hz",
        rate44100:          "44100 Hz",
        rate48000:          "48000 Hz",
        language:           "Language",
        keyboard:           "Keyboard",
        keyboardTitle:      "On-screen keyboard",
        kbdSize:            "Keyboard size",
        percent:            "{0}%",
        kbdPercentAuto:     "{0}% (auto)",
        screenPercentFit:   "{0}% (fits the window)",
        kbdAutoTitle:       "Size by the width of the screen",
        drive:              "Drive {0}",
        noDisk:             "no disk",
        hardDisk:           "Hard disk {0}",
        hddNote:            "Writes stay in the browser, the file is not changed",
        load:               "Load",
        save:               "Save",
        eject:              "Eject",
        protect:            "Write protect",
        diskDefault:        "Default",
        diskDefaultTitle:   "Put the disk of the configuration back and forget the one chosen",
        settingsBlock:      "Settings",
        keyRemap:           "Keyboard",
        keyRemapTitle:      "Host keys moved onto the numeric keypad of the machine, for a keyboard without one (DVK games)",
        keyRemapNone:       "No remapping",
        keyRemapArrows:     "Numeric keypad on arrows",
        keyRemapLetters:    "Numeric keypad on letters",
        speed:              "Speed",
        speedTitle:         "How fast the whole machine runs, devices included; the sound changes pitch",
        speed1:             "0.25x",
        speed2:             "0.5x",
        speed4:             "1x",
        speed8:             "2x",
        speed20:            "5x",
        speed40:            "10x",
        speed0:             "As fast as possible",
        rememberDisks:      "Remember disks",
        rememberDisksTitle: "Put the disks chosen last back into the drives when the machine is started again; the images are kept in this browser",
        forgetDisks:        "Forget all",
        forgetDisksTitle:   "Forget the disks of all machines",
        forgetDisksAsk:     "Forget the disks chosen for every machine? The disks in the drives now stay where they are.",
        openFile:           "Load a file",
        openFileTitle:      "Load a program into the memory of the machine, or open a saved state",
        stFileLoaded:       "File loaded: {0}",
        stFileFailed:       "Failed to load {0}: {1}",
        stInit:             "Initializing...",
        stListLoading:      "Loading machine list...",
        stListFailed:       "Failed to load machines.json: {0}",
        stWasmLoading:      "Loading WASM module...",
        stWasmFailed:       "Failed to load WASM: {0}",
        stWasmWaiting:      "Loading WASM module... still waiting after {0} s: {1}",
        stNotSecure:       "The emulator cannot start at {0}: the page is not opened over HTTPS (or from localhost), and without that the browser gives threads no shared memory",
        stNotIsolated:      "The emulator cannot start: the server does not send the Cross-Origin-Opener-Policy and Cross-Origin-Embedder-Policy headers, and without them the browser gives threads no shared memory",
        stReady:            "Ready. Select a machine to start.",
        stAssets:           "Loading machine assets...",
        stStarting:         "Starting emulation...",
        stMachineFailed:    "Failed to load machine (error {0})",
        stMachineError:     "Failed to load machine: {0}",
        stLoadFetching:     "Downloading {0}...",
        stLoadName:         "The address must name an .ext, .ext.zip, .ecats or .ecats.zip file: {0}",
        stLoadFailed:       "Failed to download {0}: {1}",
        stLoadBase:         "{0} is built on a machine this build does not have: {1}",
        stPlatformName:     "The address of the program names no file: {0}",
        stPlatformFile:     "platform={0} needs the address of a program in load=",
        stPlatformError:    "Cannot run {0}: {1}",
        stPlatformMachine:  "The platform {0} runs on {1}, which this build does not have",
        stRunning:          "Running",
        stError:            "Error: {0}",
        stDiskLoading:      "Loading disk image: {0}",
        stDiskLoaded:       "Disk image loaded: {0}",
        stDiskFailed:       "Failed to load disk image (error {0})",
        stDiskSaved:        "Disk image saved: {0}",
        stSaveFailed:       "Failed to save disk image (error {0})",
        stSaveUnsupported:  "This drive cannot save its image as {0}",
        stHddFailed:        "Failed to attach the hard disk image: {0}",
        tape:               "Tape recorder",
        tapeEmpty:          "No tape",
        tapeRecording:      "Recording",
        bytes:              "{0} B",
        tapeLoad:           "Load a tape file",
        tapeRewind:         "Rewind to the beginning",
        tapeForward:        "Wind to the end",
        tapePlay:           "Play",
        tapePause:          "Pause",
        tapeRecord:         "Record what the machine writes",
        tapeRecordStop:     "Stop recording and save the file",
        tapeMute:           "Mute the tape",
        tapeUnmute:         "Unmute the tape",
        stTapeLoaded:       "Tape loaded: {0}",
        stTapeUnknown:      "Unknown tape file format: {0}",
        stTapeFailed:       "Failed to load the tape (error {0})",
        stTapeSaved:        "Recording saved: {0}",
        stTapeNothing:      "Nothing has been recorded",
        stTapeSaveFailed:   "Failed to save the recording (error {0})",
        collapse:           "Collapse",
        expand:             "Expand",
        repoTitle:          "Source code on GitHub",
        emuverseTitle:      "Emuverse.ru, the encyclopedia of emulation (in Russian)",
        infoTitle:          "About this configuration",
        close:              "Close",
        infoMissing:        "There is no description for this configuration.",
        linkTitle:          "Copy a link to this machine with the current settings",
        stLinkCopied:       "Link copied to the clipboard",
        stLinkFailed:       "Could not copy the link: {0}",
        stUrlMachine:       "Unknown machine in the address: {0}",
        clickToStart:       "Click or press a key to start",
        aspectTitle:        "Shape of the screen. 4:3 - as on a TV set; Square screen - width equal to height; Square pixels - every pixel of the raster a square of whole screen pixels",
        aspectSquareScreen: "Square screen",
        aspectSquarePixels: "Square pixels",
        filterTitle:        "Filtering when scaling. None - sharp, columns may come out uneven at a fractional scale; Linear - even but soft; Sharp - the whole part of the scale without filtering, only the fraction smoothed; Picture tube - scan lines and the mask of a monitor",
        filterNone:         "None",
        filterLinear:       "Linear",
        filterSharp:        "Sharp",
        filterCrt:          "Picture tube",
        blendFrames:        "Blend frames",
        blendFramesTitle:   "Pictures a program alternates from frame to frame are shown as a steady mix instead of a flicker: every point is the mean of its colour and the previous different one",
        persistenceOff:     "No persistence",
        persistenceShort:   "Short persistence",
        persistenceLong:    "Long persistence",
        persistenceTitle:   "Persistence of the phosphor: a point of a picture tube fades away instead of going dark at once, and a moving cursor or scrolled text leaves a trail. Short - a common monitor (about 30 ms), long - a long-persistence tube (about 150 ms)",
        mouseSpeed:         "Mouse speed",
        blockMachine:       "Machine",
        blockScreen:        "Screen and sound",
        blockFile:          "File",
        blockDevices:       "Devices",
        stMouseCaptured:    "The mouse is captured by the machine. Press Esc, Ctrl-Alt or the middle button to release it",
    },
    ru: {
        title:              "eCat3 — эмулятор ретрокомпьютеров",
        machinesLoading:    "Загрузка списка машин...",
        selectMachine:      "-- Выберите машину --",
        power:              "Питание",
        powerTitle:         "Холодный сброс (выключить и включить)",
        reset:              "Сброс",
        resetTitle:         "Тёплый сброс",
        scale:              "Масштаб",
        screenFormat:       "Формат",
        volume:             "Громкость",
        sampleRate:         "Частота звука",
        sampleRateTitle:    "Частота дискретизации, на которой открывается звуковая карта, для всех машин. Авто — частоту выбирает машина: 22050 Гц, у машин с синтезатором или ЦАП 44100 Гц. Все, что выше ее половины, теряется",
        sampleRateAuto:     "Авто",
        rate22050:          "22050 Гц",
        rate44100:          "44100 Гц",
        rate48000:          "48000 Гц",
        language:           "Язык",
        keyboard:           "Клавиатура",
        keyboardTitle:      "Экранная клавиатура",
        kbdSize:            "Размер клавиатуры",
        percent:            "{0}%",
        kbdPercentAuto:     "{0}% (авто)",
        screenPercentFit:   "{0}% (по окну)",
        kbdAutoTitle:       "Размер по ширине экрана",
        drive:              "Дисковод {0}",
        noDisk:             "нет диска",
        hardDisk:           "Винчестер {0}",
        hddNote:            "Запись остаётся в браузере, файл не меняется",
        load:               "Загрузить",
        save:               "Сохранить",
        eject:              "Извлечь",
        protect:            "Защита от записи",
        diskDefault:        "По умолчанию",
        diskDefaultTitle:   "Вернуть диск из конфигурации и забыть выбранный",
        settingsBlock:      "Настройки",
        keyRemap:           "Клавиатура",
        keyRemapTitle:      "Клавиши хоста вместо цифрового блока машины, для клавиатуры без него (игры ДВК)",
        keyRemapNone:       "Не переназначать",
        keyRemapArrows:     "Цифровой блок стрелками",
        keyRemapLetters:    "Цифровой блок буквами",
        speed:              "Скорость",
        speedTitle:         "Насколько быстрее или медленнее идёт вся машина, вместе с устройствами; звук меняет высоту",
        speed1:             "0,25x",
        speed2:             "0,5x",
        speed4:             "1x",
        speed8:             "2x",
        speed20:            "5x",
        speed40:            "10x",
        speed0:             "Как можно быстрее",
        rememberDisks:      "Запоминать диски",
        rememberDisksTitle: "Вставлять последние выбранные диски при следующем запуске машины; образы хранятся в этом браузере",
        forgetDisks:        "Забыть все",
        forgetDisksTitle:   "Забыть диски всех машин",
        forgetDisksAsk:     "Забыть выбранные диски всех машин? Диски, вставленные сейчас, останутся на месте.",
        openFile:           "Загрузить файл",
        openFileTitle:      "Загрузить программу в память машины или открыть сохраненное состояние",
        stFileLoaded:       "Файл загружен: {0}",
        stFileFailed:       "Не удалось загрузить {0}: {1}",
        stInit:             "Инициализация...",
        stListLoading:      "Загрузка списка машин...",
        stListFailed:       "Не удалось загрузить machines.json: {0}",
        stWasmLoading:      "Загрузка модуля WASM...",
        stWasmFailed:       "Не удалось загрузить WASM: {0}",
        stWasmWaiting:      "Загрузка модуля WASM... ждём уже {0} с: {1}",
        stNotSecure:       "Эмулятор не запустится по адресу {0}: страница открыта не по HTTPS (и не с localhost), а без этого браузер не даёт потокам общей памяти",
        stNotIsolated:      "Эмулятор не запустится: сервер не отдаёт заголовки Cross-Origin-Opener-Policy и Cross-Origin-Embedder-Policy, а без них браузер не даёт потокам общей памяти",
        stReady:            "Готово. Выберите машину.",
        stAssets:           "Загрузка файлов машины...",
        stStarting:         "Запуск эмуляции...",
        stMachineFailed:    "Не удалось загрузить машину (ошибка {0})",
        stMachineError:     "Не удалось загрузить машину: {0}",
        stLoadFetching:     "Загрузка {0}...",
        stLoadName:         "В адресе должен быть файл .ext, .ext.zip, .ecats или .ecats.zip: {0}",
        stLoadFailed:       "Не удалось скачать {0}: {1}",
        stLoadBase:         "{0} построен на машине, которой нет в этой сборке: {1}",
        stPlatformName:     "В адресе программы нет имени файла: {0}",
        stPlatformFile:     "Для platform={0} нужен адрес программы в load=",
        stPlatformError:    "Не удалось запустить {0}: {1}",
        stPlatformMachine:  "Платформа {0} работает на {1}, а этой машины нет в сборке",
        stRunning:          "Работает",
        stError:            "Ошибка: {0}",
        stDiskLoading:      "Загрузка образа диска: {0}",
        stDiskLoaded:       "Образ диска загружен: {0}",
        stDiskFailed:       "Не удалось загрузить образ диска (ошибка {0})",
        stDiskSaved:        "Образ диска сохранён: {0}",
        stSaveFailed:       "Не удалось сохранить образ диска (ошибка {0})",
        stSaveUnsupported:  "Этот дисковод не умеет сохранять образ в формате {0}",
        stHddFailed:        "Не удалось вставить образ винчестера: {0}",
        tape:               "Магнитофон",
        tapeEmpty:          "Нет записи",
        tapeRecording:      "Идёт запись",
        bytes:              "{0} Б",
        tapeLoad:           "Загрузить запись",
        tapeRewind:         "Перемотать в начало",
        tapeForward:        "Перемотать в конец",
        tapePlay:           "Воспроизвести",
        tapePause:          "Пауза",
        tapeRecord:         "Записывать то, что выводит машина",
        tapeRecordStop:     "Остановить запись и сохранить файл",
        tapeMute:           "Выключить звук магнитофона",
        tapeUnmute:         "Включить звук магнитофона",
        stTapeLoaded:       "Запись загружена: {0}",
        stTapeUnknown:      "Неизвестный формат записи: {0}",
        stTapeFailed:       "Не удалось загрузить запись (ошибка {0})",
        stTapeSaved:        "Запись сохранена: {0}",
        stTapeNothing:      "Ничего не записано",
        stTapeSaveFailed:   "Не удалось сохранить запись (ошибка {0})",
        collapse:           "Свернуть",
        expand:             "Развернуть",
        repoTitle:          "Исходный код на GitHub",
        emuverseTitle:      "Emuverse.ru — энциклопедия эмуляции",
        infoTitle:          "Информация о конфигурации",
        close:              "Закрыть",
        infoMissing:        "Для этой конфигурации нет описания.",
        linkTitle:          "Скопировать ссылку на эту машину с текущими настройками",
        stLinkCopied:       "Ссылка скопирована в буфер обмена",
        stLinkFailed:       "Не удалось скопировать ссылку: {0}",
        stUrlMachine:       "В адресе указана неизвестная машина: {0}",
        clickToStart:       "Щёлкните или нажмите клавишу, чтобы запустить",
        aspectTitle:        "Форма экрана. 4:3 — как на телевизоре; Квадратный экран — ширина равна высоте; Квадратные пиксели — каждая точка растра квадратом из целого числа пикселей экрана",
        aspectSquareScreen: "Квадратный экран",
        aspectSquarePixels: "Квадратные пиксели",
        filterTitle:        "Фильтрация при масштабировании. Нет — резко, при дробном масштабе столбцы бывают разной ширины; Линейная — ровно, но мягко; Резкая — целая часть масштаба без фильтрации, сглаживается только дробная; Кинескоп — строки развертки и маска монитора",
        filterNone:         "Нет",
        filterLinear:       "Линейная",
        filterSharp:        "Резкая",
        filterCrt:          "Кинескоп",
        blendFrames:        "Смешивать кадры",
        blendFramesTitle:   "Картинки, которые программа чередует от кадра к кадру, видны ровной смесью, а не мерцанием: каждая точка показывается средним своего цвета и предыдущего, отличного от него",
        persistenceOff:     "Без послесвечения",
        persistenceShort:   "Короткое послесвечение",
        persistenceLong:    "Длинное послесвечение",
        persistenceTitle:   "Послесвечение люминофора: точка кинескопа гаснет не сразу, а плавно, и за движущимся курсором или прокручиваемым текстом тянется след. Короткое — обычный монитор (около 30 мс), длинное — трубка с длительным послесвечением (около 150 мс)",
        mouseSpeed:         "Скорость мыши",
        blockMachine:       "Машина",
        blockScreen:        "Экран и звук",
        blockFile:          "Файл",
        blockDevices:       "Устройства",
        stMouseCaptured:    "Мышь захвачена машиной. Esc, Ctrl-Alt или средняя кнопка отпускает ее",
    },
    bg: {
        title:              "eCat3 — емулатор на ретрокомпютри",
        machinesLoading:    "Зареждане на списъка с машини...",
        selectMachine:      "-- Изберете машина --",
        power:              "Захранване",
        powerTitle:         "Студен рестарт (изключване и включване)",
        reset:              "Рестарт",
        resetTitle:         "Топъл рестарт",
        scale:              "Мащаб",
        screenFormat:       "Формат",
        volume:             "Сила на звука",
        sampleRate:         "Честота на звука",
        sampleRateTitle:    "Честота на дискретизация, с която се отваря звуковата карта, за всички машини. Авто — честотата се избира от машината: 22050 Hz, при машините със синтезатор или ЦАП 44100 Hz. Всичко над половината ѝ се губи",
        sampleRateAuto:     "Авто",
        rate22050:          "22050 Hz",
        rate44100:          "44100 Hz",
        rate48000:          "48000 Hz",
        language:           "Език",
        keyboard:           "Клавиатура",
        keyboardTitle:      "Екранна клавиатура",
        kbdSize:            "Размер на клавиатурата",
        percent:            "{0}%",
        kbdPercentAuto:     "{0}% (авто)",
        screenPercentFit:   "{0}% (по прозореца)",
        kbdAutoTitle:       "Размер по ширината на екрана",
        drive:              "Флопи устройство {0}",
        noDisk:             "няма диск",
        hardDisk:           "Твърд диск {0}",
        hddNote:            "Записаното остава в браузъра, файлът не се променя",
        load:               "Зареди",
        save:               "Запази",
        eject:              "Извади",
        protect:            "Защита срещу запис",
        diskDefault:        "По подразбиране",
        diskDefaultTitle:   "Върни диска от конфигурацията и забрави избрания",
        settingsBlock:      "Настройки",
        keyRemap:           "Клавиатура",
        keyRemapTitle:      "Клавиши на хоста вместо цифровия блок на машината, за клавиатура без него (игри за ДВК)",
        keyRemapNone:       "Без пренасочване",
        keyRemapArrows:     "Цифров блок със стрелките",
        keyRemapLetters:    "Цифров блок с букви",
        speed:              "Скорост",
        speedTitle:         "Колко по-бързо или по-бавно работи цялата машина заедно с устройствата; височината на звука се променя",
        speed1:             "0,25x",
        speed2:             "0,5x",
        speed4:             "1x",
        speed8:             "2x",
        speed20:            "5x",
        speed40:            "10x",
        speed0:             "Възможно най-бързо",
        rememberDisks:      "Запомняне на дисковете",
        rememberDisksTitle: "Поставяне на последно избраните дискове при следващото стартиране на машината; образите се пазят в този браузър",
        forgetDisks:        "Забрави всички",
        forgetDisksTitle:   "Забрави дисковете на всички машини",
        forgetDisksAsk:     "Да се забравят ли избраните дискове на всички машини? Поставените в момента дискове остават на място.",
        openFile:           "Зареди файл",
        openFileTitle:      "Зареждане на програма в паметта на машината или отваряне на запазено състояние",
        stFileLoaded:       "Файлът е зареден: {0}",
        stFileFailed:       "Неуспешно зареждане на {0}: {1}",
        stInit:             "Инициализация...",
        stListLoading:      "Зареждане на списъка с машини...",
        stListFailed:       "Неуспешно зареждане на machines.json: {0}",
        stWasmLoading:      "Зареждане на модула WASM...",
        stWasmFailed:       "Неуспешно зареждане на WASM: {0}",
        stWasmWaiting:      "Зареждане на модула WASM... чакаме вече {0} с: {1}",
        stNotSecure:        "Емулаторът няма да се стартира на адрес {0}: страницата не е отворена през HTTPS (и не от localhost), а без това браузърът не дава на нишките споделена памет",
        stNotIsolated:      "Емулаторът няма да се стартира: сървърът не изпраща заглавките Cross-Origin-Opener-Policy и Cross-Origin-Embedder-Policy, а без тях браузърът не дава на нишките споделена памет",
        stReady:            "Готово. Изберете машина.",
        stAssets:           "Зареждане на файловете на машината...",
        stStarting:         "Стартиране на емулацията...",
        stMachineFailed:    "Неуспешно зареждане на машината (грешка {0})",
        stMachineError:     "Неуспешно зареждане на машината: {0}",
        stLoadFetching:     "Зареждане на {0}...",
        stLoadName:         "Адресът трябва да сочи файл .ext, .ext.zip, .ecats или .ecats.zip: {0}",
        stLoadFailed:       "Неуспешно изтегляне на {0}: {1}",
        stLoadBase:         "{0} е изграден върху машина, която липсва в тази версия: {1}",
        stPlatformName:     "В адреса на програмата няма име на файл: {0}",
        stPlatformFile:     "За platform={0} е нужен адрес на програма в load=",
        stPlatformError:    "Неуспешно стартиране на {0}: {1}",
        stPlatformMachine:  "Платформата {0} работи на {1}, която липсва в тази версия",
        stRunning:          "Работи",
        stError:            "Грешка: {0}",
        stDiskLoading:      "Зареждане на образ на диск: {0}",
        stDiskLoaded:       "Образът на диска е зареден: {0}",
        stDiskFailed:       "Неуспешно зареждане на образа на диска (грешка {0})",
        stDiskSaved:        "Образът на диска е запазен: {0}",
        stSaveFailed:       "Неуспешно запазване на образа на диска (грешка {0})",
        stSaveUnsupported:  "Това устройство не може да запазва образ във формат {0}",
        stHddFailed:        "Неуспешно поставяне на образа на твърдия диск: {0}",
        tape:               "Магнетофон",
        tapeEmpty:          "Няма запис",
        tapeRecording:      "Записва се",
        bytes:              "{0} Б",
        tapeLoad:           "Зареди запис",
        tapeRewind:         "Превъртане в началото",
        tapeForward:        "Превъртане в края",
        tapePlay:           "Възпроизвеждане",
        tapePause:          "Пауза",
        tapeRecord:         "Записвай това, което извежда машината",
        tapeRecordStop:     "Спри записа и запази файла",
        tapeMute:           "Изключи звука на магнетофона",
        tapeUnmute:         "Включи звука на магнетофона",
        stTapeLoaded:       "Записът е зареден: {0}",
        stTapeUnknown:      "Неизвестен формат на записа: {0}",
        stTapeFailed:       "Неуспешно зареждане на записа (грешка {0})",
        stTapeSaved:        "Записът е запазен: {0}",
        stTapeNothing:      "Нищо не е записано",
        stTapeSaveFailed:   "Неуспешно запазване на записа (грешка {0})",
        collapse:           "Свий",
        expand:             "Разгъни",
        repoTitle:          "Изходен код в GitHub",
        emuverseTitle:      "Emuverse.ru — енциклопедия на емулацията (на руски)",
        infoTitle:          "Информация за конфигурацията",
        close:              "Затвори",
        infoMissing:        "За тази конфигурация няма описание.",
        linkTitle:          "Копирай връзка към тази машина с текущите настройки",
        stLinkCopied:       "Връзката е копирана в клипборда",
        stLinkFailed:       "Неуспешно копиране на връзката: {0}",
        stUrlMachine:       "В адреса е посочена неизвестна машина: {0}",
        clickToStart:       "Щракнете или натиснете клавиш, за да стартирате",
        aspectTitle:        "Форма на екрана. 4:3 — като на телевизор; Квадратен екран — ширината е равна на височината; Квадратни пиксели — всяка точка от растера е квадрат от цял брой пиксели на екрана",
        aspectSquareScreen: "Квадратен екран",
        aspectSquarePixels: "Квадратни пиксели",
        filterTitle:        "Филтриране при мащабиране. Няма — рязко, при дробен мащаб колоните може да са с различна ширина; Линейно — равномерно, но меко; Рязко — цялата част на мащаба без филтриране, изглажда се само дробната; Кинескоп — редове на развивката и маска на монитора",
        filterNone:         "Няма",
        filterLinear:       "Линейно",
        filterSharp:        "Рязко",
        filterCrt:          "Кинескоп",
        blendFrames:        "Смесване на кадрите",
        blendFramesTitle:   "Картини, които програмата редува от кадър на кадър, се виждат като равномерна смес, а не като трептене: всяка точка се показва като средно на своя цвят и предишния, различен от него",
        persistenceOff:     "Без послесветене",
        persistenceShort:   "Кратко послесветене",
        persistenceLong:    "Дълго послесветене",
        persistenceTitle:   "Послесветене на луминофора: точката на кинескопа не угасва веднага, а плавно, и след движещ се курсор или превъртан текст остава следа. Кратко — обикновен монитор (около 30 ms), дълго — тръба с дълго послесветене (около 150 ms)",
        mouseSpeed:         "Скорост на мишката",
        blockMachine:       "Машина",
        blockScreen:        "Екран и звук",
        blockFile:          "Файл",
        blockDevices:       "Устройства",
        stMouseCaptured:    "Мишката е прихваната от машината. Esc, Ctrl-Alt или средният бутон я освобождават",
    },
};

let lang = "en";

function t(key, ...args) {
    const text = (I18N[lang] && I18N[lang][key]) || I18N.en[key] || key;
    return text.replace(/\{(\d+)\}/g, (m, i) => (args[i] !== undefined ? String(args[i]) : m));
}

// The saved choice, otherwise the main language of the browser
function detectLanguage() {
    // lang= of the address, for this visit only, like the rest of it
    if (urlParams.lang && I18N[urlParams.lang]) return urlParams.lang;
    const saved = settings.get("lang", null);
    if (saved && I18N[saved]) return saved;
    const list = (navigator.languages && navigator.languages.length) ? navigator.languages : [navigator.language];
    const first = String(list[0] || "").toLowerCase();
    return first.startsWith("ru") ? "ru" : first.startsWith("bg") ? "bg" : "en";
}

// The status is kept as a key, not as text, so a change of language translates
// the message already on the screen
let statusState = { key: "stInit", cls: "", args: [] };

function setStatus(key, cls, ...args) {
    statusState = { key: key, cls: cls || "", args: args };
    renderStatus();
    if (embedMode && cls === "error") console.error("eCat3:", t(key, ...args));
}

function renderStatus() {
    const el = document.getElementById("status");
    el.textContent = t(statusState.key, ...statusState.args);
    el.className = statusState.cls;
}

function applyLanguage(value) {
    lang = I18N[value] ? value : "en";
    document.documentElement.lang = lang;
    document.title = t("title");
    for (const el of document.querySelectorAll("[data-i18n]")) el.textContent = t(el.dataset.i18n);
    for (const el of document.querySelectorAll("[data-i18n-title]")) {
        el.title = t(el.dataset.i18nTitle);
        // A button with an icon and no caption is named by its hint
        if (!el.textContent.trim()) el.setAttribute("aria-label", el.title);
    }
    document.getElementById("lang").value = lang;
    renderStatus();
    renderDeviceOptions();
    renderDrives();
    renderTapes();
    updateKbdScaleUi();
    for (const block of pageBlocks) block.renderHint();
}

function setupLanguageSelect() {
    const select = document.getElementById("lang");
    select.addEventListener("change", () => {
        settings.set("lang", select.value);
        applyLanguage(select.value);
    });
    releaseFocus(select);
}

// ============================================================================
// Keyboard handling
// ============================================================================

function getModifiers(event) {
    let mods = 0;
    if (event.shiftKey)   mods |= EmuModifier.ShiftModifier;
    if (event.ctrlKey)    mods |= EmuModifier.ControlModifier;
    if (event.altKey)     mods |= EmuModifier.AltModifier;
    return mods;
}

function translateKeyEvent(event) {
    // Ctrl+Break resets the machine, as on the desktop: Cancel is what Windows
    // gives for it there. Without Ctrl it is a key of the machine (Ф17 of the МС 7004)
    if (event.key === "Cancel" || (event.code === "Pause" && event.ctrlKey)) return EmuKey.Cancel;

    // Try code-based mapping first (layout-independent)
    if (event.shiftKey && SHIFTED_CODES[event.code] !== undefined)
        return SHIFTED_CODES[event.code].charCodeAt(0);
    let emuKey = CODE_TO_EMUKEY[event.code];
    if (emuKey !== undefined) return emuKey;

    // Fallback: use event.key for printable characters
    if (event.key.length === 1) {
        let code = event.key.toUpperCase().charCodeAt(0);
        // ASCII printable range maps directly
        if (code >= 0x20 && code <= 0x7e) return code;
    }

    return null;
}

function setupKeyboard(module) {
    // What went down on each physical key. The release lifts that same key: the
    // symbol depends on Shift, and with Shift let go first the key
    // would come up as ' while " is still held in the machine
    const held = new Map();

    const send = (emuKey, mods, press) =>
        module.ccall("wasm_key_event", "number", ["number", "number", "number"], [emuKey, mods, press ? 1 : 0]);

    function onKey(event, press) {
        const id = event.code || event.key;

        // The zoom of the page belongs to the browser. A key that went down
        // in the machine before Ctrl still comes up there
        if ((event.ctrlKey || event.metaKey) && ZOOM_KEYS.has(event.code) && !held.has(id)) return;

        // The browser's autorepeat is dropped, as the window drops Qt's
        // (isAutoRepeat): a machine repeats a held key by itself if it ever does,
        // and the УК-НЦ, which does not, got a stream of presses
        if (press && (event.repeat || held.has(id))) {
            if (held.has(id)) event.preventDefault();
            return;
        }

        if (press) {
            // Don't intercept when focused on UI controls
            if (event.target.tagName === "SELECT" || event.target.tagName === "INPUT"
                || event.target.tagName === "TEXTAREA" || event.target.isContentEditable) return;
            // Nor while the info window is open: Esc closes it, it is not a key of the machine
            if (document.getElementById("info-dialog").open) return;
            const emuKey = translateKeyEvent(event);
            if (emuKey === null || !send(emuKey, getModifiers(event), true)) return;
            held.set(id, emuKey);
        } else {
            // A key that went down in the machine comes up there, wherever the
            // focus has moved since
            if (!held.has(id)) return;
            send(held.get(id), getModifiers(event), false);
            held.delete(id);
        }

        // A key delivered to the machine must not also open e.g. the browser's
        // Save, Print or Find dialog. Leave shortcuts alone before machine load.
        event.preventDefault();
    }

    document.addEventListener("keydown", (e) => onKey(e, true));
    document.addEventListener("keyup", (e) => onKey(e, false));

    // A key held while the page loses the focus never sends its keyup here
    window.addEventListener("blur", () => {
        for (const emuKey of held.values()) send(emuKey, 0, false);
        held.clear();
    });
}

// ============================================================================
// On-screen keyboard
// ============================================================================
//
// The drawing is the same SVG the desktop uses. Keys are elements whose id is
// the machine's own name for them ("key_1"), so no table has to be mirrored
// here: the id goes straight back to the emulator.

let kbdPollTimer = null;
let kbdShown = new Set();
let kbdHeldId = null;
let kbdLatched = [];
let kbdDark = new Set();
let kbdLampKeys = new Set();
let kbdResetSeen = 0;

function kbdRelease(module) {
    if (kbdHeldId !== null) {
        module.ccall("wasm_key_event_id", null, ["string", "number"], [kbdHeldId, 0]);
        kbdHeldId = null;
    }
}

function kbdReleaseAll(module) {
    kbdRelease(module);
    for (const id of kbdLatched)
        module.ccall("wasm_key_event_id", null, ["string", "number"], [id, 0]);
    kbdLatched = [];
}

function kbdPoll(module, panel) {
    // The machine has been reset since the last look: it holds nothing any
    // more, so the latches shown here are stale. They are dropped rather than
    // released - there is nothing left to release, and a release would press
    // the modifier back on. The key under the pointer is kept: its release
    // still has to reach the machine, or the key that caused the reset (СБР)
    // stays lit for good
    const seq = module.ccall("wasm_kbd_reset_count", "number", [], []);
    if (seq !== kbdResetSeen) {
        kbdResetSeen = seq;
        kbdLatched = [];
    }

    const text = module.ccall("wasm_keys_pressed", "string", [], []);
    const now = new Set(text ? text.split(",") : []);
    // A latched modifier the machine has let go of by itself - one marked
    // "once" in the key table, released after the next key - is not latched
    // here any more either: the next click has to press it on, not off
    kbdLatched = kbdLatched.filter((id) => now.has(id));
    // A key whose lamp is drawn is left alone: the alphabet belongs on the
    // picture once, where the machine itself shows it
    for (const id of kbdLampKeys) now.delete(id);

    for (const id of kbdShown)
        if (!now.has(id)) {
            const el = panel.querySelector("#" + CSS.escape(id));
            if (el) el.classList.remove("pressed");
        }
    for (const id of now)
        if (!kbdShown.has(id)) {
            const el = panel.querySelector("#" + CSS.escape(id));
            if (el) el.classList.add("pressed");
        }
    kbdShown = now;

    // A lamp shows what the machine is in, not what the user presses, so it is
    // driven by state: the unlit one is blacked out and the burning one is left
    // exactly as the drawing has it
    const dark = module.ccall("wasm_leds_dark", "string", [], []);
    const off = new Set(dark ? dark.split(",") : []);
    for (const id of kbdDark)
        if (!off.has(id)) {
            const el = panel.querySelector("#" + CSS.escape(id));
            if (el) el.classList.remove("led-off");
        }
    for (const id of off)
        if (!kbdDark.has(id)) {
            const el = panel.querySelector("#" + CSS.escape(id));
            if (el) el.classList.add("led-off");
        }
    kbdDark = off;
}

function setupOnScreenKeyboard(module) {
    const panel = document.getElementById("kbd-panel");
    const button = document.getElementById("btn-keyboard");

    if (kbdPollTimer !== null) { clearInterval(kbdPollTimer); kbdPollTimer = null; }
    kbdReleaseAll(module);
    kbdShown = new Set();
    kbdDark = new Set();
    kbdLampKeys = new Set();
    kbdResetSeen = module.ccall("wasm_kbd_reset_count", "number", [], []);
    panel.innerHTML = "";
    panel.hidden = true;
    button.classList.remove("active");
    kbdBaseWidth = 0;
    layoutKeyboard();

    const path = module.ccall("wasm_keyboard_picture", "string", [], []);
    if (!path) { button.hidden = true; return; }

    let svg;
    try {
        svg = module.FS.readFile(path, { encoding: "utf8" });
    } catch (e) {
        console.warn("Keyboard picture not readable:", path, e);
        button.hidden = true;
        return;
    }

    // The picture is machine data, not code: a <script> in it would run with
    // the page's privileges, so it goes before the drawing reaches the DOM
    panel.innerHTML = svg.replace(/<script[\s\S]*?<\/script>/gi, "");

    // Only the keys the machine really has react, the way the desktop window
    // does: a drawing shared between machines then lights up just what fits
    const ids = module.ccall("wasm_key_ids", "string", [], []);
    const known = new Set(ids ? ids.split(",") : []);
    let found = 0;
    for (const el of panel.querySelectorAll('[id^="key_"]')) {
        if (known.has(el.id)) found++;
        else el.classList.add("unknown");
    }
    if (!found) {
        panel.innerHTML = "";
        button.hidden = true;
        return;
    }
    // Only a machine with a drawing gets the button at all
    button.disabled = false;
    button.hidden = false;

    const svgEl = panel.querySelector("svg");
    kbdBaseWidth = svgEl ? svgBaseWidth(svgEl) : 0;
    layoutKeyboard();

    for (const pair of (module.ccall("wasm_led_keys", "string", [], []) || "").split(",")) {
        const [led, key] = pair.split("=");
        if (key && panel.querySelector("#" + CSS.escape(led))) kbdLampKeys.add(key);
    }

    //The panel is polled only while it is open, so the lamps are set once here
    kbdPoll(module, panel);

    const keyOf = (target) => {
        const el = target.closest ? target.closest('[id^="key_"]') : null;
        return (el && known.has(el.id)) ? el.id : null;
    };

    const send = (id, press) =>
        module.ccall("wasm_key_event_id", null, ["string", "number"], [id, press ? 1 : 0]);

    panel.addEventListener("pointerdown", (e) => {
        const id = keyOf(e.target);
        if (id === null) return;
        e.preventDefault();

        // A finger or a mouse has one contact point, so a modifier the hardware
        // expects to be held is clicked on and off instead. The core decides
        // which is which, so the page and the desktop window agree.
        const mode = module.ccall("wasm_key_click_mode", "number", ["string"], [id]);
        if (mode === 2) {
            send(id, true);
            send(id, false);
        } else if (mode === 1) {
            const at = kbdLatched.indexOf(id);
            if (at >= 0) { kbdLatched.splice(at, 1); send(id, false); }
            else { kbdLatched.push(id); send(id, true); }
        } else {
            send(id, true);
            kbdHeldId = id;
            if (e.target.setPointerCapture) e.target.setPointerCapture(e.pointerId);
        }
        kbdPoll(module, panel);
    });

    const up = (e) => { if (kbdHeldId !== null) { kbdRelease(module); kbdPoll(module, panel); } };
    panel.addEventListener("pointerup", up);
    panel.addEventListener("pointercancel", up);
    panel.addEventListener("lostpointercapture", up);
    window.addEventListener("blur", up);
    document.addEventListener("visibilitychange", () => { if (document.hidden) up(); });

    button.onclick = () => {
        panel.hidden = !panel.hidden;
        // A switch that is on is drawn filled
        button.classList.toggle("active", !panel.hidden);
        updateKbdScaleUi();
        if (panel.hidden) {
            clearInterval(kbdPollTimer);
            kbdPollTimer = null;
            kbdReleaseAll(module);
        } else if (kbdPollTimer === null) {
            kbdPollTimer = setInterval(() => kbdPoll(module, panel), 40);
        }
    };
}

// ============================================================================
// Keyboard size
// ============================================================================
//
// 100% is 2 px per millimetre of the drawing, so the keyboards of different
// machines keep their real proportions. Until a size is picked the panel is as
// wide as the screen and follows it; once picked, it stays that size whatever
// the screen does.

const KBD_PX_PER_MM = 2;
const KBD_MIN = 50;
const KBD_MAX = 200;
const KBD_STEP = 10;

let kbdBaseWidth = 0;   // px at 100%; 0 when the machine has no drawing

function svgBaseWidth(svg) {
    const m = /^\s*([\d.]+)\s*(mm|px)?\s*$/i.exec(svg.getAttribute("width") || "");
    if (m && parseFloat(m[1]) > 0) {
        const value = parseFloat(m[1]);
        return (m[2] && m[2].toLowerCase() === "mm") ? value * KBD_PX_PER_MM : value;
    }
    const vb = svg.viewBox && svg.viewBox.baseVal;
    return (vb && vb.width > 0) ? vb.width : 0;
}

// A size given in the address: stands in for the saved one until the user picks
// a size. undefined when the address has none, null for auto
let kbdScaleFromUrl = urlParams.kbdScale === null ? undefined
    : urlParams.kbdScale === "auto" ? null
    : clamp(Math.round(urlParams.kbdScale / KBD_STEP) * KBD_STEP, KBD_MIN, KBD_MAX);

// The size picked by the user, or null while the panel follows the screen
function kbdScaleChosen() {
    if (kbdScaleFromUrl !== undefined) return kbdScaleFromUrl;
    const value = parseInt(settings.get("kbdScale", ""), 10);
    return isNaN(value) ? null : clamp(value, KBD_MIN, KBD_MAX);
}

// The width of the screen block as it stands on the page: the picture with its
// black margins and border. A keyboard following the canvas alone came out
// narrower than the block above it
function screenCssWidth() {
    return document.getElementById("canvas-wrap").getBoundingClientRect().width;
}

function layoutKeyboard() {
    const panel = document.getElementById("kbd-panel");
    let width = 0;
    if (kbdBaseWidth > 0) {
        const chosen = kbdScaleChosen();
        width = Math.round((chosen !== null) ? kbdBaseWidth * chosen / 100 : (screenCssWidth() || kbdBaseWidth));
        panel.style.width = width + "px";
    } else {
        panel.style.width = "";
    }
    placeKeyboard(width);
    updateKbdScaleUi();
}

function updateKbdScaleUi() {
    const range = document.getElementById("kbd-scale");
    const label = document.getElementById("kbd-scale-value");
    const minus = document.getElementById("kbd-minus");
    const plus = document.getElementById("kbd-plus");
    const auto = document.getElementById("kbd-auto");

    // Sizing a keyboard that is not on the page means nothing, so the controls
    // are shown only together with it
    document.getElementById("kbd-size").hidden =
        kbdBaseWidth <= 0 || document.getElementById("kbd-panel").hidden;

    if (kbdBaseWidth <= 0) {
        range.disabled = minus.disabled = plus.disabled = auto.disabled = true;
        label.textContent = "";
        return;
    }

    const chosen = kbdScaleChosen();
    // Following the screen the slider is only an indication: the panel itself
    // is exactly as wide as the screen, not a multiple of the step
    const value = (chosen !== null) ? chosen
        : clamp(Math.round(screenCssWidth() / kbdBaseWidth * 100 / KBD_STEP) * KBD_STEP, KBD_MIN, KBD_MAX);

    range.disabled = false;
    range.value = value;
    paintRange(range);
    minus.disabled = value <= KBD_MIN;
    plus.disabled = value >= KBD_MAX;
    // Nothing to go back to while the size already follows the screen
    auto.disabled = chosen === null;
    label.textContent = t(chosen !== null ? "percent" : "kbdPercentAuto", value);
}

function setKbdScale(value) {
    kbdScaleFromUrl = undefined;
    settings.set("kbdScale", clamp(Math.round(value / KBD_STEP) * KBD_STEP, KBD_MIN, KBD_MAX));
    layoutKeyboard();
}

// Back to the width of the screen: a size is not so much set as unpicked, and
// a size never picked is exactly what following the screen means
function setKbdAuto() {
    kbdScaleFromUrl = undefined;
    settings.remove("kbdScale");
    layoutKeyboard();
}

function setupKeyboardSize() {
    const range = document.getElementById("kbd-scale");
    range.addEventListener("input", () => setKbdScale(parseInt(range.value, 10)));
    releaseFocus(range);
    document.getElementById("kbd-minus").addEventListener("click",
        () => setKbdScale(parseInt(range.value, 10) - KBD_STEP));
    document.getElementById("kbd-plus").addEventListener("click",
        () => setKbdScale(parseInt(range.value, 10) + KBD_STEP));
    document.getElementById("kbd-auto").addEventListener("click", setKbdAuto);
    layoutKeyboard();
    watchKeyboardPlace();
}

// The query that stacks #app in shell.html: a phone, a portrait tablet
const stackedQuery = window.matchMedia("(max-width: 720px), (orientation: portrait) and (pointer: coarse)");

// The columns stand one above another on a phone, and on any window when the
// screen was made larger than the room between the side columns
// (updateCanvasSize sets the class)
function layoutStacked() {
    return stackedQuery.matches || document.getElementById("app").classList.contains("stacked");
}

// A keyboard no wider than the screen goes right under it, in the middle
// column, where it belongs with the picture. A wider one would push the side
// columns apart there, so it takes the row of its own under all the columns.
// Stacked one above another the columns would leave it below the right one,
// out of sight of the screen, so there it always goes under the screen. The
// node is moved, not copied: its listeners and pressed keys stay with it
function placeKeyboard(width) {
    const panel = document.getElementById("kbd-panel");
    // Half a pixel for the rounding of a width that follows the screen
    const under = layoutStacked() || width <= screenCssWidth() + 0.5;
    const parent = document.getElementById(under ? "col-center" : "kbd-row");
    if (panel.parentElement !== parent) parent.appendChild(panel);
}

function watchKeyboardPlace() {
    stackedQuery.addEventListener("change", layoutKeyboard);
}

// ============================================================================
// Machine loading
// ============================================================================

let loadedBundles = new Set();

async function fetchAndMount(module, url, mountPath) {
    if (loadedBundles.has(url)) return;

    let response = await fetch(versioned(url));
    if (!response.ok) throw new Error(`Failed to fetch ${url}: ${response.status}`);

    let buffer = await response.arrayBuffer();
    let data = new Uint8Array(buffer);

    // The bundle is a simple archive: for each file, a null-terminated name + 4-byte LE size + raw content
    let offset = 0;
    while (offset < data.length) {
        // Read null-terminated filename
        let nameEnd = offset;
        while (nameEnd < data.length && data[nameEnd] !== 0) nameEnd++;
        if (nameEnd === offset) break; // Empty name = end of archive
        let name = new TextDecoder().decode(data.subarray(offset, nameEnd));
        offset = nameEnd + 1;

        // Read 4-byte LE file size
        if (offset + 4 > data.length) break;
        let size = (data[offset] | (data[offset+1] << 8) | (data[offset+2] << 16) | (data[offset+3] << 24)) >>> 0;
        offset += 4;

        // Read file content
        if (offset + size > data.length) break;
        let content = data.subarray(offset, offset + size);
        offset += size;

        // Create directory structure and write file
        let fullPath = mountPath + "/" + name;
        let dir = fullPath.substring(0, fullPath.lastIndexOf("/"));
        mkdirRecursive(module, dir);
        module.FS.writeFile(fullPath, content);
    }

    loadedBundles.add(url);
}

function mkdirRecursive(module, path) {
    let parts = path.split("/").filter(p => p.length > 0);
    let current = "";
    for (let part of parts) {
        current += "/" + part;
        try {
            module.FS.mkdir(current);
        } catch (e) {
            // Directory may already exist
            if (e.errno !== 20) { /* EEXIST */ }
        }
    }
}

// beforeStart, when given, is awaited once the files are in place and before
// the machine is started: a machine that starts by itself waits there for the
// first click, see waitForActivation()
async function loadMachine(module, machinePath, bundleUrl, dataBundleUrl, beforeStart = null) {
    // The pointer captured for the machine being replaced is given back first
    if (document.pointerLockElement) document.exitPointerLock();

    try {
        setStatus("stAssets", "loading");

        // Load shared data bundle (charmaps, keyboard maps) if provided
        if (dataBundleUrl) {
            console.log("Loading data bundle:", dataBundleUrl);
            await fetchAndMount(module, dataBundleUrl, "/data");
        }

        // Load machine-specific bundle. A saved state has none: it carries
        // its own configuration, ROMs and key tables inside itself
        if (bundleUrl) {
            console.log("Loading machine bundle:", bundleUrl);
            await fetchAndMount(module, bundleUrl, "");
        }

        if (beforeStart) {
            setStatus("clickToStart", "");
            await beforeStart();
        }

        console.log("Bundles loaded. Calling wasm_load_machine:", machinePath);
        setStatus("stStarting", "loading");

        await prepareRememberedDisks(module, machinePath);

        let result = module.ccall("wasm_load_machine", "number", ["string"], [machinePath]);

        // The drives and the options belong to the machine loaded now, or to
        // none at all. Options are named after the configuration file, the way
        // the desktop names them in its ini
        // The desktop drops the last extension only: "x.ext.zip" keeps ".ext"
        const configKey = machinePath.replace(/^.*\//, "").replace(/\.[^.]*$/, "");
        if (!embedMode) setupDrives(module, configKey);
        setupDeviceOptions(module, configKey);
        setupMouseSpeed(module);
        setupTapes(module, configKey);
        setupOpenFile(module);

        if (result !== 0) {
            // A machine of this build fails at most on a bug; one downloaded
            // by the address fails on its own contents, and then the message
            // of the core is the only thing that says what is wrong with it
            const message = module.ccall("wasm_last_error", "string", [], []);
            // The path inside the emulator means nothing to the reader: the
            // name of the file is what he gave the page
            const name = machinePath.replace(/^.*\//, "");
            if (message) setStatus("stMachineError", "error", coreMessage(message.split(machinePath).join(name)));
            else setStatus("stMachineFailed", "error", result);
            return false;
        }

        setStatus("stRunning", "success");
        sendVolume(module);

        // Resume audio context (miniaudio creates it but browsers suspend it without user gesture)
        if (window.miniaudio && window.miniaudio.unlock) {
            window.miniaudio.unlock();
        }

        // Enable controls
        document.getElementById("btn-reset").disabled = false;
        document.getElementById("btn-power").disabled = false;

        // The drawing belongs to the machine, so it is rebuilt on every load
        if (!embedMode) setupOnScreenKeyboard(module);
        return true;

    } catch (err) {
        console.error("loadMachine error:", err);
        let msg = (err instanceof Error) ? err.message : String(err);
        setStatus("stError", "error", msg);
        return false;
    }
}

// ============================================================================
// Configuration info
// ============================================================================
//
// The description the desktop shows beside a machine in its chooser: the .md
// file next to the configuration, turned into HTML by the same md4c call.

let currentMachine = null;
// The address a downloaded machine came from, for the link button, and the
// line the list of machines gets for it
let currentLoadUrl = null;
// The platform and the address of a program run by platform=, for the link
// button; null once another machine is picked
let currentPlatform = null;
// The machine being loaded is that of a platform launch
let platformLaunching = false;
let urlOption = null;
// Starts a machine from bytes the page has in hand, set up by initEcat(): the
// file button lives outside that closure and needs the same path a load=
// address takes
let startMachineFile = null;
const URL_MACHINE_ID = "__url__";
// The table of platforms and the launch scripts (deploy/launch/), packed by
// package_machines.py. Fetched only for an address with platform=
const LAUNCH_BUNDLE = "bundles/launch.bundle";

function setupInfoDialog(module) {
    const dialog = document.getElementById("info-dialog");
    const button = document.getElementById("btn-info");

    document.getElementById("info-close").addEventListener("click", () => dialog.close());
    // A click on the dimmed page lands on the dialog element itself
    dialog.addEventListener("click", (e) => { if (e.target === dialog) dialog.close(); });
    // The typing goes back to the machine, not to the button that opened it
    dialog.addEventListener("close", () => button.blur());

    button.addEventListener("click", () => {
        if (currentMachine) showMachineInfo(module, currentMachine);
    });
}

function showMachineInfo(module, machine) {
    const dialog = document.getElementById("info-dialog");
    const body = document.getElementById("info-body");

    document.getElementById("info-title").textContent = machine.name;

    // An extension without a description of its own shows that of its base
    const path = machine.md_path || machine.cfg_path.replace(MACHINE_SUFFIX, ".md");
    // In the language of the page when the machine has that translation
    // (<stem>.<lang>.md beside it, see package_machines.py), else the Russian one
    const translated = path.replace(/\.md$/, "." + lang + ".md");
    const html = module.ccall("wasm_md2html", "string", ["string"], [translated])
        || module.ccall("wasm_md2html", "string", ["string"], [path]);
    body.innerHTML = "";
    if (html) {
        // The descriptions are files of the project, still nothing in them runs
        body.innerHTML = html.replace(/<script[\s\S]*?<\/script>/gi, "");
        for (const a of body.querySelectorAll("a[href]")) {
            a.target = "_blank";
            a.rel = "noopener";
        }
    } else {
        element("p", "info-missing", body).textContent = t("infoMissing");
    }

    dialog.showModal();
    body.scrollTop = 0;
}

// ============================================================================
// Device options
// ============================================================================
//
// What the desktop puts on its toolbar as dropdowns - so far the output type
// of a display. A choice is kept per configuration, device and option, under
// the name the desktop gives it in its ini, and put back on every load.

// The core hands over the untranslated strings of the desktop. Their
// translations are those of src/translations/*.ts: package_machines.py writes
// them into device_options.json, {language: {source: translation}}, which the
// page loads with the machine list. Without it the options stay in English
let DEVICE_OPTION_TEXT = {};

function optionText(text) {
    const table = DEVICE_OPTION_TEXT[lang];
    return (table && table[text]) || text;
}

let deviceOptions = [];

function readDeviceOptions(module) {
    const text = module.ccall("wasm_device_options", "string", [], []);
    const list = [];
    for (const line of (text || "").split("\n")) {
        if (!line) continue;
        const f = line.split("\t");
        const values = [];
        for (let i = 5; i + 1 < f.length; i += 2) values.push({ id: parseInt(f[i], 10), title: f[i + 1] });
        list.push({ device: f[0], id: parseInt(f[1], 10), toggle: f[2] === "toggle", title: f[3],
                    current: parseInt(f[4], 10), values: values });
    }
    return list;
}

function setupDeviceOptions(module, configKey) {
    const box = document.getElementById("options");
    box.innerHTML = "";
    deviceOptions = readDeviceOptions(module);

    const apply = (opt, value) =>
        module.ccall("wasm_set_device_option", "number", ["string", "number", "number"], [opt.device, opt.id, value]);

    for (const opt of deviceOptions) {
        const key = "option." + configKey + "_" + opt.device + "_" + opt.id;
        const group = element("div", "group", box);

        // Two positions, off and on: a button that stays pressed while it is on
        if (opt.toggle) {
            opt.button = element("button", "", group);
            opt.button.type = "button";
            const show = (on) => {
                opt.button.classList.toggle("active", on);
                opt.button.setAttribute("aria-pressed", on ? "true" : "false");
            };
            const saved = parseInt(settings.get(key, ""), 10);
            if (saved === 0 || saved === 1) {
                apply(opt, saved);
                show(saved === 1);
            } else {
                show(opt.current !== 0);
            }
            opt.button.addEventListener("click", () => {
                const value = opt.button.classList.contains("active") ? 0 : 1;
                apply(opt, value);
                settings.set(key, value);
                show(value === 1);
                opt.button.blur();
            });
            continue;
        }

        opt.caption = element("label", "caption", group);
        opt.select = element("select", "", group);
        opt.select.id = "option-" + opt.device + "-" + opt.id;
        opt.caption.htmlFor = opt.select.id;
        for (const v of opt.values) element("option", "", opt.select).value = v.id;

        // A saved choice goes to the device at once; without one the list shows
        // what the device starts with, which need not be the first value (a
        // socket with "default = ay")
        const saved = parseInt(settings.get(key, ""), 10);
        if (opt.values.some((v) => v.id === saved)) {
            opt.select.value = saved;
            apply(opt, saved);
        } else if (opt.values.some((v) => v.id === opt.current)) {
            opt.select.value = opt.current;
        }

        opt.select.addEventListener("change", () => {
            const value = parseInt(opt.select.value, 10);
            apply(opt, value);
            settings.set(key, value);
        });
        releaseFocus(opt.select);
    }
    renderDeviceOptions();
}

function renderDeviceOptions() {
    for (const opt of deviceOptions) {
        if (opt.toggle) {
            opt.button.textContent = optionText(opt.title);
            continue;
        }
        opt.caption.textContent = optionText(opt.title);
        opt.values.forEach((v, i) => { opt.select.options[i].textContent = optionText(v.title); });
    }
    if (mouse.speedCaption) mouse.speedCaption.textContent = t("mouseSpeed");
}

// ============================================================================
// Machine mouse
// ============================================================================
//
// The desktop grabs the host pointer for the mouse of the machine (see
// MainWindow::eventFilter), the page locks it with the Pointer Lock API. A
// click on the screen captures it, and the click itself is not given to the
// machine. The movement goes over with the event, as on the desktop; Ctrl-Alt or
// the middle button give the pointer back, and so does Esc, which the browser
// keeps to itself, and leaving the page.

// This often the page checks that the mouse is still plugged in; the steps
// themselves go over with each event (sent in portions, they lagged)
const MOUSE_FLUSH_MS = 40;
// The choices of the desktop menu "Mouse speed"; a setting of the host, not of a machine
const MOUSE_SPEEDS = [200, 150, 100, 50, 25, 12];

const mouse = {
    supported: false,
    captured: false,
    accX: 0,
    accY: 0,
    buttons: 0,
    timer: 0,
    speed: 25,
    speedCaption: null,
};

function mouseState(module) {
    return module.ccall("wasm_mouse_state", "number", [], []);
}

function setupMouse(module) {
    const saved = parseInt(settings.get("mouseSpeed", ""), 10);
    mouse.speed = MOUSE_SPEEDS.includes(saved) ? saved : 25;

    // All the canvases sit in the wrap, and the filtering swaps them; the
    // lock is taken by the wrap, so a change of filtering does not drop it
    const wrap = document.getElementById("canvas-wrap");
    mouse.supported = typeof wrap.requestPointerLock === "function";
    if (!mouse.supported) return;

    // Buttons: bit 0 left, bit 1 right, -1 unchanged
    const send = (dx, dy, buttons) =>
        module.ccall("wasm_mouse_event", null, ["number", "number", "number"], [dx, dy, buttons]);

    const sendSteps = (buttonsChanged) => {
        const dx = Math.trunc(mouse.accX);
        const dy = Math.trunc(mouse.accY);
        mouse.accX -= dx;
        mouse.accY -= dy;
        if (dx === 0 && dy === 0 && !buttonsChanged) return;
        send(dx, dy, buttonsChanged ? mouse.buttons : -1);
    };

    const flush = (buttonsChanged) => {
        // The socket may have been switched to something else meanwhile
        if (mouse.captured && !buttonsChanged && mouseState(module) !== 2) {
            document.exitPointerLock();
            return;
        }
        sendSteps(buttonsChanged);
    };

    const buttonBit = (e) => (e.button === 0) ? 1 : ((e.button === 2) ? 2 : 0);

    // Only a real mouse captures. A finger also produces a mousedown, and Chrome
    // on Android grants the lock to it: every tap on the page then went to the
    // capture, and a phone has neither Esc nor Ctrl-Alt to give it back
    wrap.addEventListener("pointerdown", (e) => {
        if (e.pointerType !== "mouse") return;
        if (mouse.captured || e.button !== 0 || mouseState(module) !== 2) return;
        e.preventDefault();
        // Refused for a moment after Esc; newer browsers reject the promise,
        // older ones only fire pointerlockerror, and either way nothing is lost
        const request = wrap.requestPointerLock();
        if (request && typeof request.catch === "function") request.catch(() => {});
    });

    // A touch while captured (a tablet with a mouse) gives the pointer back:
    // the fingers are then the only way out
    document.addEventListener("pointerdown", (e) => {
        if (mouse.captured && e.pointerType !== "mouse") document.exitPointerLock();
    }, true);

    // While locked every event goes to the wrap; the capturing click has
    // already been handled above when its own release arrives, and a release
    // of a button the machine never saw pressed is not passed on
    document.addEventListener("mousedown", (e) => {
        if (!mouse.captured) return;
        e.preventDefault();
        if (e.button === 1) {
            document.exitPointerLock();
            return;
        }
        const bit = buttonBit(e);
        if (bit !== 0 && (mouse.buttons & bit) === 0) {
            mouse.buttons |= bit;
            flush(true);
        }
    });

    document.addEventListener("mouseup", (e) => {
        if (!mouse.captured) return;
        e.preventDefault();
        const bit = buttonBit(e);
        if (bit !== 0 && (mouse.buttons & bit) !== 0) {
            mouse.buttons &= ~bit;
            flush(true);
        }
    });

    document.addEventListener("mousemove", (e) => {
        if (!mouse.captured) return;
        // At 100% a line of the machine's screen crossed by the pointer is a
        // step, the line measured on the page as the desktop measures it on
        // the widget: the scale, the aspect and the zoom are all in it
        const canvas = document.getElementById("canvas");
        const shown = parseFloat(canvas.style.height) || canvas.height;
        const line = Math.max(1, (canvas.height > 0) ? shown / canvas.height : 1);
        const k = mouse.speed / 100 / line;
        mouse.accX += e.movementX * k;
        mouse.accY += e.movementY * k;
        sendSteps(false);
    });

    document.addEventListener("contextmenu", (e) => {
        if (mouse.captured) e.preventDefault();
    });

    // Ctrl-Alt gives the pointer back. The keys still reach the machine:
    // swallowing one would leave the other held there
    document.addEventListener("keydown", (e) => {
        if (mouse.captured && ((e.key === "Control" && e.altKey) || (e.key === "Alt" && e.ctrlKey)))
            document.exitPointerLock();
    });

    // The browser ends the lock on its own too - Esc, another tab or window -
    // so the capture follows this event, not the calls above
    document.addEventListener("pointerlockchange", () => {
        const on = document.pointerLockElement === wrap;
        if (on === mouse.captured) return;

        if (on) {
            mouse.captured = true;
            mouse.accX = 0;
            mouse.accY = 0;
            mouse.buttons = 0;
            mouse.timer = setInterval(() => flush(false), MOUSE_FLUSH_MS);
            setStatus("stMouseCaptured", "success");
            return;
        }

        clearInterval(mouse.timer);
        // What is still on its way, and the buttons let go: the machine must
        // not be left with a button held by a pointer that has gone
        mouse.accX = 0;
        mouse.accY = 0;
        if (mouse.buttons !== 0) {
            mouse.buttons = 0;
            flush(true);
        }
        mouse.captured = false;
        if (statusState.key === "stMouseCaptured") setStatus("stRunning", "success");
    });
}

// The speed is offered with the device options of a machine that has a mouse,
// whether plugged in or not: the socket is chosen right there
function setupMouseSpeed(module) {
    mouse.speedCaption = null;
    if (!mouse.supported || mouseState(module) === 0) return;

    const group = element("div", "group", document.getElementById("options"));
    mouse.speedCaption = element("label", "caption", group);
    const select = element("select", "", group);
    select.id = "mouse-speed";
    mouse.speedCaption.htmlFor = select.id;
    for (const speed of MOUSE_SPEEDS) {
        const option = element("option", "", select);
        option.value = speed;
        option.textContent = speed + "%";
    }
    select.value = mouse.speed;
    select.addEventListener("change", () => {
        mouse.speed = parseInt(select.value, 10);
        settings.set("mouseSpeed", mouse.speed);
    });
    releaseFocus(select);
    renderDeviceOptions();
}

// ============================================================================
// Direct file loading
// ============================================================================
//
// The "Load a file" of the desktop: a program goes straight into the memory of
// the machine, bypassing tape and disk. Only a configuration whose system
// section names the files it takes ("files") gets the button.

// The messages of the core come as "{Context|text}"; the Russian ones are
// those of src/translations/ru_ru.ts
const CORE_MESSAGE_TEXT = {
    ru: {
        "Unknown file type":                         "Неизвестный тип файла",
        "Error reading":                             "Ошибка чтения",
        "Error reading HEX file":                    "Ошибка чтения HEX-файла",
        "Error reading header data!":                "Ошибка чтения заголовка файла!",
        "Error reading preamble data!":              "Ошибка чтения преамбулы файла!",
        "Error reading CRC bytes!":                  "Не удалось прочитать CRC!",
        "File is smaller than expected!":            "Размер файла меньше ожидаемого!",
        "Unable to find a RAM page to store data":   "Не получилось найти страницу памяти для записи данных",
        "Unable to find an expected preamble byte 0xE6!":     "Не удалось найти байт преамбулы 0xE6!",
        "Unable to find an expected finalization byte 0xE6!": "Не удалось найти байт завершения 0xE6!",
        "Can't load the file: all ramdisks are full!":        "Не удалось загрузить файл: все ram-диски уже заполнены!",
        "Error reading config file":                  "Ошибка чтения файла конфигурации компьютера",
        "Error reading the archive":                  "Ошибка чтения архива",
        "The archive must hold exactly one .ext file at its top level": "В корне архива должен быть ровно один файл .ext",
        "An extension can only be based on a .cfg file": "Базой расширения может быть только файл .cfg",
        "No cache directory to unpack into":          "Нет временного каталога для распаковки",
        "No cache directory for inline data":         "Нет временного каталога для встроенных данных",
        "Error writing file":                         "Ошибка записи файла",
        "Invalid base64 data":                        "Некорректные данные base64",
        "Unknown directive":                          "Неизвестная директива",
        "Directive without a value":                  "У директивы нет значения",
        "Duplicate directive":                        "Директива повторяется",
        "Expected device:property":                   "Ожидалась строка вида устройство:свойство",
        "Unterminated {":                             "Не закрыта скобка {",
        "Unexpected text after the property":         "Лишний текст после свойства",
        "The extension has no @extends":              "В расширении нет директивы @extends",
        "The extension has no @version":              "В расширении нет директивы @version",
        "No such device in the base configuration":   "В базовой конфигурации нет такого устройства",
        "No such property in the base configuration, it must be written exactly as there": "В базовой конфигурации нет такого свойства; его нужно записать в точности как там",
        "The base configuration has several lines with this key, add the value of the one to remove": "В базовой конфигурации несколько строк с этим ключом, укажите значение удаляемой",
        "The base configuration has several lines with this key, remove them first": "В базовой конфигурации несколько строк с этим ключом, сначала удалите их",
        "The base configuration has this property with other modifiers, remove it first": "В базовой конфигурации это свойство записано с другими модификаторами, сначала удалите его",
        "Unknown platform":                          "Неизвестная платформа",
        "The platform does not run files of this type":"Платформа не запускает файлы такого типа",
        "The archive holds no file this platform runs":"В архиве нет файла, который запускает эта платформа",
        "The archive holds several programs":        "В архиве несколько программ",
        "The table of platforms is not found":       "Не найдена таблица платформ",
        "File is not found":                         "Файл не найден",
        "The archive is too large":                  "Архив слишком большой",
        "The archive holds too many files":          "В архиве слишком много файлов",
        "A launch script must start with MACHINE":   "Сценарий запуска должен начинаться с MACHINE",
        "PLATFORM expects a platform and a file":    "PLATFORM: нужны платформа и файл",
        "Incorrect disk image size for":             "Некорректный размер файла образа",
        "Error opening file":                        "Ошибка открытия файла",
    },
    bg: {
        "Unknown file type": "Неизвестен тип файл",
        "Error reading": "Грешка при четене",
        "Error reading HEX file": "Грешка при четене на HEX файл",
        "Error reading header data!": "Грешка при четене на заглавката на файла!",
        "Error reading preamble data!": "Грешка при четене на преамбюла на файла!",
        "Error reading CRC bytes!": "Грешка при четене на CRC!",
        "File is smaller than expected!": "Файлът е по-малък от очакваното!",
        "Unable to find a RAM page to store data": "Не е намерена страница от паметта за записване на данните",
        "Unable to find an expected preamble byte 0xE6!": "Не е намерен байтът на преамбюла 0xE6!",
        "Unable to find an expected finalization byte 0xE6!": "Не е намерен завършващият байт 0xE6!",
        "Can't load the file: all ramdisks are full!": "Файлът не може да се зареди: всички RAM дискове са пълни!",
        "Error reading config file": "Грешка при четене на конфигурационния файл",
        "Error reading the archive": "Грешка при четене на архива",
        "The archive must hold exactly one .ext file at its top level": "В корена на архива трябва да има точно един файл .ext",
        "An extension can only be based on a .cfg file": "Основа на разширение може да бъде само файл .cfg",
        "No cache directory to unpack into": "Няма временна папка за разархивиране",
        "No cache directory for inline data": "Няма временна папка за вградените данни",
        "Error writing file": "Грешка при запис на файла",
        "Invalid base64 data": "Некоректни данни base64",
        "Unknown directive": "Непозната директива",
        "Directive without a value": "Директива без стойност",
        "Duplicate directive": "Повтаряща се директива",
        "Expected device:property": "Очаква се низ от вида устройство:свойство",
        "Unterminated {": "Незатворена скоба {",
        "Unexpected text after the property": "Излишен текст след свойството",
        "The extension has no @extends": "В разширението няма директива @extends",
        "The extension has no @version": "В разширението няма директива @version",
        "No such device in the base configuration": "В базовата конфигурация няма такова устройство",
        "No such property in the base configuration, it must be written exactly as there": "В базовата конфигурация няма такова свойство; то трябва да е записано точно както там",
        "The base configuration has several lines with this key, add the value of the one to remove": "В базовата конфигурация има няколко реда с този ключ, посочете стойността на премахвания",
        "The base configuration has several lines with this key, remove them first": "В базовата конфигурация има няколко реда с този ключ, първо ги премахнете",
        "The base configuration has this property with other modifiers, remove it first": "В базовата конфигурация това свойство е записано с други модификатори, първо го премахнете",
        "Unknown platform": "Непозната платформа",
        "The platform does not run files of this type": "Платформата не стартира файлове от този тип",
        "The archive holds no file this platform runs": "В архива няма файл, който тази платформа стартира",
        "The archive holds several programs": "В архива има няколко програми",
        "The table of platforms is not found": "Таблицата с платформите не е намерена",
        "File is not found": "Файлът не е намерен",
        "The archive is too large": "Архивът е твърде голям",
        "The archive holds too many files": "Архивът съдържа твърде много файлове",
        "A launch script must start with MACHINE": "Сценарият за стартиране трябва да започва с MACHINE",
        "PLATFORM expects a platform and a file": "PLATFORM: нужни са платформа и файл",
        "Incorrect disk image size for": "Некоректен размер на образа на диска за",
        "Error opening file": "Грешка при отваряне на файла",
    },
};

function coreMessage(message) {
    const table = CORE_MESSAGE_TEXT[lang];
    return message.replace(/\{[^|{}]*\|([^{}]*)\}/g, (m, text) => (table && table[text]) || text);
}

// The accept list of the file input of the machine. Machine files open
// through the same button, so their endings are offered whatever the machine
// itself takes. A filter that also offers all files restricts nothing, as its
// dialog on the desktop does not
function acceptFor(filter) {
    if (/\*\.\*/.test(filter)) return "";
    const list = filterExtensions(filter);
    for (const ext of OUTSIDE_MACHINE_EXTS)
        if (!list.includes(ext)) list.push(ext);
    return list.join(",");
}

function setupOpenFile(module) {
    if (mcpMode) return; // Only McpSession may replace a machine in this mode.
    const button = document.getElementById("btn-open");
    const input = document.getElementById("open-file");

    const files = module.ccall("wasm_system_files", "string", [], []);
    // The button is there for every machine now, not only for one that names
    // files of its own in its system section: a saved state opens through it,
    // and the УК-НЦ, which names none, is exactly the machine whose states one
    // wants to open
    button.hidden = false;
    input.accept = acceptFor(files || "");

    // Assigned, not added: the machine changes, the button stays
    button.onclick = () => {
        button.blur();
        input.click();
    };
    input.onchange = () => {
        const file = input.files[0];
        // A file that carries a machine replaces the machine, the way the
        // desktop dialog treats one; anything else goes into its memory
        // Cleared so that the same file can be loaded again
        const done = !file ? Promise.resolve()
            : OUTSIDE_MACHINE_SUFFIX.test(file.name) ? openMachine(file)
            : openFile(module, file);
        done.then(() => { input.value = ""; });
    };
}

// A machine file picked on this computer: the same bytes a load= address would
// bring, from the other side
async function openMachine(file) {
    if (startMachineFile === null) return;
    try {
        await startMachineFile(file.name, new Uint8Array(await file.arrayBuffer()));
    } catch (err) {
        console.error("Machine file load error:", err);
        setStatus("stError", "error", (err && err.message) || String(err));
    }
}

async function openFile(module, file) {
    try {
        const data = new Uint8Array(await file.arrayBuffer());
        // The extension decides the format, so the name stays as it is
        mkdirRecursive(module, "/tmp/open");
        const path = "/tmp/open/" + file.name;
        module.FS.writeFile(path, data);

        const error = module.ccall("wasm_open_file", "string", ["string"], [path]);
        try { module.FS.unlink(path); } catch (e) { /* already gone */ }

        if (!error) setStatus("stFileLoaded", "success", file.name);
        else setStatus("stFileFailed", "error", file.name, coreMessage(error.split(path).join(file.name)));
    } catch (err) {
        console.error("File load error:", err);
        setStatus("stError", "error", err.message);
    }
}

// ============================================================================
// Disk drives
// ============================================================================
//
// A block per drive of the configuration. The core is asked for the list on
// every load and polled for the lamp, the disk and the protection, so whatever
// changes them elsewhere shows up here as well.

let drives = [];
let drivesTimer = null;

function readDrives(module) {
    const text = module.ccall("wasm_fdd_info", "string", [], []);
    const list = [];
    for (const line of (text || "").split("\n")) {
        if (!line) continue;
        const f = line.split("\t");
        list.push({
            kind: "fdd",
            name: f[0],
            loaded: f[1] === "1",
            protected: f[2] === "1",
            led: f[3] === "1",
            file: f[4] || "",
            files: f[5] || "",
            filesSave: f[6] || "",
            title: f[7] || "",
        });
    }
    return list.concat(readHardDisks(module));
}

// "Образы дисков Орион-128 (*.odi)|*.odi" -> [".odi"]
function filterExtensions(filter) {
    const list = [];
    const re = /\*\.([A-Za-z0-9_]+)/g;
    let m;
    while ((m = re.exec(filter)) !== null) {
        const ext = "." + m[1].toLowerCase();
        if (!list.includes(ext)) list.push(ext);
    }
    return list;
}

// Every block that folds, in the order the page holds them. The ones built per
// machine are made anew for every machine, so those taken off the page leave
// the list as the next one is registered
const collapsibleBlocks = [];

// The blocks on the screen now: what the address describes and what it can put
// back. A block whose content this machine lacks is hidden and left out
function visibleBlocks() {
    return collapsibleBlocks.filter((b) => b.root.isConnected && !b.root.hidden);
}

// A block that folds down to its head line: the head is a button, the body the
// rest. Shared by the blocks written into the page and those built per machine.
// urlName is how the address calls it, see blockStates(). folded is how the
// block starts when neither the address nor a choice by hand says otherwise
function makeCollapsible(root, head, body, settingKey, urlName, folded = false) {
    const block = { root, head, body, urlName };
    block.apply = (collapsed) => {
        root.classList.toggle("collapsed", collapsed);
        body.hidden = collapsed;
        head.setAttribute("aria-expanded", String(!collapsed));
        block.renderHint();
    };
    block.renderHint = () => { head.title = t(body.hidden ? "expand" : "collapse"); };

    head.addEventListener("click", () => {
        const collapsed = !body.hidden;
        block.apply(collapsed);
        settings.set(settingKey, collapsed ? "1" : "0");
        // A block folded or opened by hand stops following the address
        urlParams.blocks.delete(urlName);
        // The typing belongs to the machine, not to this button
        head.blur();
    });

    for (let i = collapsibleBlocks.length - 1; i >= 0; i--)
        if (!collapsibleBlocks[i].root.isConnected) collapsibleBlocks.splice(i, 1);
    collapsibleBlocks.push(block);

    // What the address says stands in for the saved choice, and that for the
    // default of the block
    const fromUrl = urlParams.blocks.get(urlName);
    const saved = settings.get(settingKey, null);
    block.apply(fromUrl !== undefined ? fromUrl : saved !== null ? saved === "1" : folded);
    return block;
}

// A drive or a tape block. The state is kept per configuration and device, so
// every machine remembers its own
function collapsibleBlock(className, settingKey, urlName, folded = false) {
    const root = element("div", className);
    const head = element("button", "block-head drive-head", root);
    head.type = "button";
    element("span", "block-chevron", head).textContent = "▼";
    const body = element("div", "block-body", root);
    return makeCollapsible(root, head, body, settingKey, urlName, folded);
}

// The blocks of shell.html, the side columns. Folded or not is a choice about
// the page, not about a machine, so there is one setting per block. A block
// whose content this machine lacks is hidden: the content is watched rather
// than every place that shows or hides it being taught about the block
const BLOCK_CONTENT = { file: "btn-open", keyboard: "btn-keyboard", options: "options" };
const pageBlocks = [];

function setupPageBlocks() {
    for (const root of document.querySelectorAll(".block[data-block]")) {
        const name = root.dataset.block;
        pageBlocks.push(makeCollapsible(root, root.querySelector(".block-head"),
                                        root.querySelector(".block-body"), "collapsed.block_" + name, name));

        const content = BLOCK_CONTENT[name] ? document.getElementById(BLOCK_CONTENT[name]) : null;
        if (!content) continue;
        // A button is there when it is not hidden, a box when it has something in it
        const sync = () => {
            root.hidden = content.hidden || (content.tagName === "DIV" && content.children.length === 0);
        };
        new MutationObserver(sync).observe(content, { attributes: true, attributeFilter: ["hidden"], childList: true });
        sync();
    }
}

// ----------------------------------------------------------------------------
// Remembered disks
// ----------------------------------------------------------------------------
//
// The same entries as the [Disks] of the desktop ini - the key is the machine
// file and the drive ("computers/agat/Agat-7-max.ext|fdd1"), the value the
// image and its protection ("tmp/fdd1/game.dsk|0", an empty image for an
// ejected disk) - kept in localStorage as disk.<key>. The core writes them; the
// page only stores them and hands them back before the next start, when the
// core restores them before the machine runs, as on the desktop.
//
// A file of the visitor's computer cannot be opened again by its name, so the
// bytes of a remembered floppy are kept in IndexedDB under the same key
// (localStorage holds a few MB in all). A hard disk image is not kept at all -
// it may be hundreds of MB: only its ejection and protection are remembered.

const DISK_DB_NAME = "ecat3";
const DISK_DB_STORE = "disks";
let diskDbPromise = null;

function rememberDisksOn() {
    return settings.get("rememberDisks", "0") === "1";
}

// null where the browser gives no IndexedDB (a private window may not): the
// floppies are then not remembered, the rest still is
function diskDb() {
    if (!diskDbPromise) {
        diskDbPromise = new Promise((resolve) => {
            try {
                const request = indexedDB.open(DISK_DB_NAME, 1);
                request.onupgradeneeded = () => request.result.createObjectStore(DISK_DB_STORE);
                request.onsuccess = () => resolve(request.result);
                request.onerror = () => resolve(null);
                request.onblocked = () => resolve(null);
            } catch (e) {
                resolve(null);
            }
        });
    }
    return diskDbPromise;
}

// One request in its own transaction; its result once the transaction is
// committed, null on any failure
async function diskDbRequest(mode, makeRequest) {
    const db = await diskDb();
    if (!db) return null;
    return new Promise((resolve) => {
        try {
            const tx = db.transaction(DISK_DB_STORE, mode);
            const request = makeRequest(tx.objectStore(DISK_DB_STORE));
            tx.oncomplete = () => resolve(request.result === undefined ? true : request.result);
            tx.onerror = () => resolve(null);
            tx.onabort = () => resolve(null);
        } catch (e) {
            resolve(null);
        }
    });
}

function diskEntries(prefix) {
    const list = [];
    try {
        const full = "ecat3.disk." + prefix;
        for (let i = 0; i < localStorage.length; i++) {
            const name = localStorage.key(i);
            if (name && name.startsWith(full))
                list.push([name.substring("ecat3.disk.".length), localStorage.getItem(name)]);
        }
    } catch (e) {
        // No storage, nothing remembered
    }
    return list;
}

function hasDiskEntry(key) {
    return !!key && settings.get("disk." + key, null) !== null;
}

function forgetDiskEntry(key) {
    settings.remove("disk." + key);
    diskDbRequest("readwrite", (store) => store.delete(key));
}

// "path|protect" -> the path, "" for no image
function diskEntryFile(value) {
    const bar = value.lastIndexOf("|");
    return bar < 0 ? "" : value.substring(0, bar);
}

// After the visitor changed what a drive holds. The core decides what the
// entry is (nothing, when the drive is as the configuration has it)
async function rememberDisk(module, drive) {
    if (!rememberDisksOn()) return;
    const answer = module.ccall("wasm_disk_remember", "string", ["string"], [drive.name]) || "";
    const tab = answer.indexOf("\t");
    if (tab <= 0) return;
    const key = answer.substring(0, tab);
    const value = answer.substring(tab + 1);
    const file = diskEntryFile(value);

    if (!value || (drive.kind === "hdd" && file.startsWith("host/"))) {
        if (value) module.ccall("wasm_disk_set_entry", null, ["string", "string"], [key, ""]);
        forgetDiskEntry(key);
        renderDrives();
        return;
    }
    // An image the page put into MEMFS is gone with the tab: its bytes are
    // kept. One of the machine's bundle is fetched again on the next start
    if (file.startsWith("tmp/")) {
        let stored = null;
        try {
            const data = module.FS.readFile("/" + file);
            stored = await diskDbRequest("readwrite", (store) => store.put(data, key));
        } catch (e) {
            stored = null;
        }
        if (!stored) {
            // Without the bytes the entry could not be restored anyway
            forgetDiskEntry(key);
            renderDrives();
            return;
        }
    } else if (!file) {
        diskDbRequest("readwrite", (store) => store.delete(key));
    }
    settings.set("disk." + key, value);
    renderDrives();
}

// Called right before the machine is loaded: the core gets the entries of
// this machine, the images they name are put back into MEMFS
async function prepareRememberedDisks(module, machinePath) {
    // A saved state carries its media itself, and a program run by its
    // platform expects the configuration's own, as a script on the desktop does
    const on = !mcpMode && rememberDisksOn() && !platformLaunching && !/\.ecats(\.zip)?$/i.test(machinePath);
    module.ccall("wasm_disks_prepare", null, ["number"], [on ? 1 : 0]);
    if (!on) return;
    // The key of the core: the machine file relative to the root of MEMFS
    const prefix = machinePath.replace(/^\/+/, "") + "|";
    for (const [key, value] of diskEntries(prefix)) {
        const file = diskEntryFile(value);
        if (file.startsWith("tmp/")) {
            const data = await diskDbRequest("readonly", (store) => store.get(key));
            // Bytes lost (storage cleared): the configuration's disk stays
            if (!(data instanceof Uint8Array)) continue;
            try {
                const path = "/" + file;
                module.FS.mkdirTree(path.substring(0, path.lastIndexOf("/")));
                module.FS.writeFile(path, data);
            } catch (e) {
                continue;
            }
        }
        module.ccall("wasm_disk_set_entry", null, ["string", "string"], [key, value]);
    }
}

function forgetAllDisks() {
    for (const [key] of diskEntries("")) settings.remove("disk." + key);
    diskDbRequest("readwrite", (store) => store.clear());
    renderDrives();
}

// Settings > Keyboard: host keys moved onto the keypad of the machine, by the
// tables its configuration names. The emulator keeps the mode across loads
function setupKeyRemap(module) {
    const select = document.getElementById("key-remap");
    const send = () => module.ccall("wasm_set_key_remap", null, ["number"], [parseInt(select.value, 10)]);
    select.value = settings.get("keyRemap", "0");
    if (select.selectedIndex < 0) select.value = "0";
    send();
    select.addEventListener("change", () => {
        settings.set("keyRemap", select.value);
        send();
    });
    releaseFocus(select);
}

// Settings > Speed: emulated time against the wall clock, in quarters (4 =
// 1x, 0 = as fast as possible, silent). The whole machine, not its processor;
// the emulator keeps it across loads
// Screen and sound > Volume, in percent. The core sets it on the sound devices
// of the machine loaded, so every new machine gets it again (sendVolume after
// wasm_load_machine)
const VOLUME_STEP = 5;

function sendVolume(module) {
    module.ccall("wasm_set_volume", null, ["number"],
        [parseInt(document.getElementById("volume").value, 10)]);
}

function setVolume(module, value) {
    const range = document.getElementById("volume");
    range.value = clamp(Math.round(value / VOLUME_STEP) * VOLUME_STEP, 0, 100);
    settings.set("volume", range.value);
    paintRange(range);
    unlockAudio();
    sendVolume(module);
}

function setupVolume(module) {
    const range = document.getElementById("volume");
    const saved = parseInt(settings.get("volume", ""), 10);
    if (!isNaN(saved)) range.value = clamp(saved, 0, 100);
    paintRange(range);
    sendVolume(module);
    range.addEventListener("input", () => setVolume(module, parseInt(range.value, 10)));
    releaseFocus(range);
    for (const [id, dir] of [["volume-minus", -1], ["volume-plus", +1]]) {
        const button = document.getElementById(id);
        button.addEventListener("click",
            () => setVolume(module, parseInt(range.value, 10) + dir * VOLUME_STEP));
        releaseFocus(button);
    }
}

// Screen and sound > Sample rate: the rate the audio device is opened at, 0 -
// each machine's own. The core keeps it in its ini in memory, which every
// machine load reads, and opens the device of a running machine again (a short
// gap). Sent before the first machine, like the speed
function setupSampleRate(module) {
    const select = document.getElementById("sample-rate");
    const send = () => module.ccall("wasm_set_sample_rate", null, ["number"], [parseInt(select.value, 10)]);
    select.value = settings.get("sampleRate", "0");
    if (select.selectedIndex < 0) select.value = "0";
    send();
    select.addEventListener("change", () => {
        settings.set("sampleRate", select.value);
        send();
        // The new AudioContext is made suspended; the change is the
        // visitor's own gesture, which lets it play
        unlockAudio();
    });
    releaseFocus(select);
}

function setupSpeed(module) {
    const select = document.getElementById("speed");
    const send = () => module.ccall("wasm_set_speed", null, ["number"], [parseInt(select.value, 10)]);
    select.value = settings.get("speed", "4");
    if (select.selectedIndex < 0) select.value = "4";
    send();
    select.addEventListener("change", () => {
        settings.set("speed", select.value);
        send();
    });
    releaseFocus(select);
}

// Screen > Blend frames: the core puts the mean of a frame and the one before
// it, so colours a program mixes by alternating frames do not flicker. The
// core keeps it across loads (its ini in memory). blend= of the address holds
// until the box is changed by hand, like aspect= and filter=
let blendFromUrl = urlParams.blend;

function blendOn() {
    if (blendFromUrl !== null) return blendFromUrl;
    return settings.get("blendFrames", "0") === "1";
}

function setupFrameBlending(module) {
    const box = document.getElementById("blend-frames");
    const send = () => module.ccall("wasm_set_frame_blending", null, ["number"], [box.checked ? 1 : 0]);
    box.checked = blendOn();
    send();
    box.addEventListener("change", () => {
        blendFromUrl = null;
        settings.set("blendFrames", box.checked ? "1" : "0");
        send();
    });
    releaseFocus(box);
}

// Screen > Persistence: the core fades every point by the time since the frame
// before. Kept by the core like blending; persist= of the address holds until
// the list is changed by hand
let persistFromUrl = urlParams.persist;

function persistenceMode() {
    if (persistFromUrl !== null) return persistFromUrl;
    return persistenceId(settings.get("persistence", "0")) || "0";
}

function setupPersistence(module) {
    const select = document.getElementById("persistence");
    const send = () => module.ccall("wasm_set_persistence", null, ["number"], [parseInt(select.value, 10) || 0]);
    select.value = persistenceMode();
    send();
    select.addEventListener("change", () => {
        persistFromUrl = null;
        settings.set("persistence", select.value);
        send();
    });
    releaseFocus(select);
}

function setupDiskSettings() {
    const box = document.getElementById("remember-disks");
    box.checked = rememberDisksOn();
    // Turning it off keeps the entries: they are neither applied nor updated
    // until it is on again
    box.addEventListener("change", () => settings.set("rememberDisks", box.checked ? "1" : "0"));
    releaseFocus(box);
    const forget = document.getElementById("forget-disks");
    forget.addEventListener("click", () => {
        if (window.confirm(t("forgetDisksAsk"))) forgetAllDisks();
    });
    releaseFocus(forget);
}

function setupDrives(module, configKey) {
    if (drivesTimer !== null) { clearInterval(drivesTimer); drivesTimer = null; }
    const box = document.getElementById("drives");
    box.innerHTML = "";
    drives = readDrives(module);
    for (const drive of drives) {
        drive.ui = buildDrive(module, drive, configKey);
        box.appendChild(drive.ui.root);
    }
    renderDrives();
    if (drives.length) drivesTimer = setInterval(() => pollDrives(module), 200);
}

function pollDrives(module) {
    const now = readDrives(module);
    for (const drive of drives) {
        const state = now.find((d) => d.name === drive.name);
        if (!state) continue;
        drive.loaded = state.loaded;
        drive.protected = state.protected;
        drive.led = state.led;
        drive.file = state.file;
    }
    renderDrives();
}

function buildDrive(module, drive, configKey) {
    const ui = {};
    // An empty drive starts folded: its head line still says "no disk", and a
    // machine with four drives and one disk shows that one. Only the start -
    // a block is not folded under the hand that has just ejected the disk
    ui.block = collapsibleBlock("drive", "collapsed." + configKey + "_" + drive.name, drive.name, !drive.loaded);
    ui.root = ui.block.root;
    const body = ui.block.body;

    // The lamp stays in the head line: a folded drive still shows it is busy
    const head = ui.block.head;
    ui.led = element("span", "drive-led", head);
    ui.title = element("span", "drive-title", head);
    // The disk goes into the head line too, so that the block is one line lower
    ui.file = element("span", "drive-file", head);
    // The device name only when it says more than the title (not "dw" under "DW")
    if (drive.title.toLowerCase() !== drive.name.toLowerCase())
        element("span", "drive-device", head).textContent = drive.name;

    if (drive.kind === "hdd") ui.note = element("div", "drive-note", body);

    const buttons = element("div", "row", body);
    ui.load = element("button", "", buttons);
    ui.save = element("button", "", buttons);
    ui.eject = element("button", "", buttons);
    ui.reset = element("button", "", buttons);
    drive.diskKey = module.ccall("wasm_disk_key", "string", ["string"], [drive.name]) || "";

    const input = element("input", "", body);
    input.type = "file";
    input.hidden = true;
    const exts = filterExtensions(drive.files);
    if (exts.length) input.accept = exts.join(",");

    const protect = element("label", "drive-protect", body);
    ui.protect = element("input", "", protect);
    ui.protect.type = "checkbox";
    ui.protectText = element("span", "", protect);

    ui.load.addEventListener("click", () => input.click());
    input.addEventListener("change", async () => {
        const file = input.files[0];
        if (file && drive.kind === "hdd") await loadHardDisk(module, drive, file);
        else if (file) await loadDisk(module, drive, file);
        // Cleared so that the same file can be loaded again
        input.value = "";
    });
    const api = drive.kind === "hdd" ? "wasm_hdd_" : "wasm_fdd_";
    ui.save.addEventListener("click", () => drive.kind === "hdd" ? saveHardDisk(module, drive) : saveDisk(module, drive));
    ui.eject.addEventListener("click", () => {
        module.ccall(api + "eject", "number", ["string"], [drive.name]);
        rememberDisk(module, drive);
        pollDrives(module);
    });
    ui.reset.addEventListener("click", () => {
        const key = module.ccall("wasm_disk_default", "string", ["string"], [drive.name]);
        if (key) forgetDiskEntry(key);
        pollDrives(module);
    });
    ui.protect.addEventListener("change", () => {
        module.ccall(api + "protect", "number", ["string", "number"], [drive.name, ui.protect.checked ? 1 : 0]);
        rememberDisk(module, drive);
        pollDrives(module);
    });
    releaseFocus(ui.protect);

    return ui;
}

function renderDrives() {
    const count = { fdd: 0, hdd: 0 };
    drives.forEach((drive) => {
        const ui = drive.ui;
        const number = ++count[drive.kind];
        // The name the configuration gives (MY0, A:), the number otherwise
        ui.title.textContent = drive.title || t(drive.kind === "hdd" ? "hardDisk" : "drive", number);
        if (ui.note) ui.note.textContent = t("hddNote");
        ui.block.renderHint();
        ui.file.textContent = "(" + (drive.loaded ? drive.file : t("noDisk")) + ")";
        ui.file.title = drive.loaded ? drive.file : "";
        ui.led.classList.toggle("on", drive.led);
        ui.load.textContent = t("load");
        ui.save.textContent = t("save");
        ui.eject.textContent = t("eject");
        ui.reset.textContent = t("diskDefault");
        ui.reset.title = t("diskDefaultTitle");
        ui.protectText.textContent = t("protect");
        ui.save.disabled = !drive.loaded;
        ui.eject.disabled = !drive.loaded;
        // Whenever something is remembered, the setting on or off: it is also
        // how an entry is got rid of
        ui.reset.disabled = !hasDiskEntry(drive.diskKey);
        ui.protect.checked = drive.protected;
    });
}

async function loadDisk(module, drive, file) {
    setStatus("stDiskLoading", "loading", file.name);
    try {
        const data = new Uint8Array(await file.arrayBuffer());

        // Write file to Emscripten virtual FS, then tell C++ to load it. A
        // directory per drive: two disks of one name in two drives are two
        // files, which matters once they are remembered by their paths
        const dir = "/tmp/" + drive.name;
        module.FS.mkdirTree(dir);
        const path = dir + "/" + file.name;
        module.FS.writeFile(path, data);

        const result = module.ccall("wasm_load_file", "number", ["string", "string"], [drive.name, path]);
        if (result === 0) {
            setStatus("stDiskLoaded", "", file.name);
            await rememberDisk(module, drive);
        }
        else setStatus("stDiskFailed", "error", result);
    } catch (err) {
        console.error("Disk load error:", err);
        setStatus("stError", "error", err.message);
    }
    pollDrives(module);
}

// The image is written to the virtual FS in the first format the drive saves
// to, named after the disk in it, and handed to the browser as a download
function saveDisk(module, drive) {
    const exts = filterExtensions(drive.filesSave);
    const ext = exts.length ? exts[0] : ".dsk";
    let base = drive.file.replace(/^.*[\\/]/, "");
    const dot = base.lastIndexOf(".");
    if (dot > 0) base = base.substring(0, dot);
    const fileName = (base || drive.name) + ext;

    mkdirRecursive(module, "/tmp/save");
    const path = "/tmp/save/" + fileName;
    try { module.FS.unlink(path); } catch (e) { /* nothing left from before */ }

    const result = module.ccall("wasm_fdd_save", "number", ["string", "string"], [drive.name, path]);
    if (result !== 0) {
        setStatus("stSaveFailed", "error", result);
        return;
    }

    // save_image() answers success for a format it does not write at all, so
    // the file itself is the proof
    let data;
    try {
        data = module.FS.readFile(path);
        module.FS.unlink(path);
    } catch (e) {
        setStatus("stSaveUnsupported", "error", ext);
        return;
    }

    downloadFile(fileName, data);
    setStatus("stDiskSaved", "", fileName);
}

// ============================================================================
// Hard disks
// ============================================================================
//
// A hard disk image is not copied into the virtual FS: it can be hundreds of
// megabytes, and that FS is the tab's memory. The File stays where the
// visitor picked it, and a worker of its own reads the pieces the machine
// asks for (see "Hard disk images from the visitor's computer" in
// wasm_main.cpp for the mailbox). Writes stay in memory, the file is never
// changed; Save hands the image with them to the browser as a new file.

const HOST_FILE_WORKER = `
onmessage = ({ data: file }) => {
    const reader = new FileReaderSync();
    onmessage = event => readHostFile(file, reader, event.data);
    postMessage("ready");
};

function readHostFile(file, reader, { memory, box }) {
    const at = box >>> 2;
    let seen = 0;
    for (;;) {
        Atomics.wait(new Int32Array(memory.buffer), at, seen);
        let w = new Int32Array(memory.buffer);
        const seq = Atomics.load(w, at);
        if (seq === seen) continue;
        seen = seq;
        const length = w[at + 2];
        let result = -1;
        if (length >= 0) {
            const ptr = w[at + 3] >>> 0;
            const offset = (w[at + 4] >>> 0) + (w[at + 5] >>> 0) * 4294967296;
            try {
                const data = new Uint8Array(reader.readAsArrayBuffer(file.slice(offset, offset + length)));
                new Uint8Array(memory.buffer).set(data, ptr);
                result = data.length;
            } catch (e) { /* the file went away: the machine sees a read error */ }
            w = new Int32Array(memory.buffer);
        }
        Atomics.store(w, at + 6, result);
        Atomics.store(w, at + 1, seq);
        Atomics.notify(w, at + 1);
        if (length < 0) break;
    }
    close();
}`;

let hostFileWorkerUrl = null;

// Chrome needs the main event loop to deliver a disk-backed File. Wait for
// that delivery before wasm_hdd_load blocks the page reading the first sector.
// Allocate the mailbox only once there is a worker to answer its stop request.
async function startHostFileWorker(file) {
    if (!hostFileWorkerUrl)
        hostFileWorkerUrl = URL.createObjectURL(new Blob([HOST_FILE_WORKER], { type: "text/javascript" }));
    const worker = new Worker(hostFileWorkerUrl);
    let timer;
    try {
        await new Promise((resolve, reject) => {
            worker.onmessage = e => { if (e.data === "ready") resolve(); };
            worker.onerror = e => reject(new Error(e.message || "Hard disk worker failed"));
            timer = setTimeout(() => reject(new Error("Hard disk worker startup timed out")), 10000);
            worker.postMessage(file);
        });
        return worker;
    } catch (err) {
        worker.terminate();
        throw err;
    } finally {
        clearTimeout(timer);
        worker.onmessage = worker.onerror = null;
    }
}

function readHardDisks(module) {
    const text = module.ccall("wasm_hdd_info", "string", [], []);
    const list = [];
    for (const line of (text || "").split("\n")) {
        if (!line) continue;
        const f = line.split("\t");
        list.push({
            kind: "hdd",
            name: f[0],
            loaded: f[1] === "1",
            protected: f[2] === "1",
            led: f[3] === "1",
            file: (f[4] || "").replace(/^\/host\/\d+\//, ""),
            files: f[5] || "",
            filesSave: f[5] || "",
            title: f[6] || "",
        });
    }
    return list;
}

async function loadHardDisk(module, drive, file) {
    if (!file.size) {
        setStatus("stHddFailed", "error", file.name);
        return;
    }
    setStatus("stDiskLoading", "loading", file.name);
    drive.ui.load.disabled = true;
    let worker, id;
    try {
        worker = await startHostFileWorker(file);
        if (!drives.includes(drive)) return; // The machine changed during startup.
        id = module.ccall("wasm_host_file_create", "number", ["number"], [file.size]);
        if (!id) throw new Error("Cannot allocate hard disk mailbox");
        const box = module.ccall("wasm_host_file_box", "number", ["number"], [id]);
        worker.postMessage({ memory: module.ecatMemory, box });
        worker = null; // HostFile now owns the worker.
        const path = "/host/" + id + "/" + file.name;
        const result = module.ccall("wasm_hdd_load", "number", ["string", "string"], [drive.name, path]);
        if (result === 0) {
            setStatus("stDiskLoaded", "", file.name);
            // A hard disk image is not kept in the browser (hundreds of MB):
            // this drops whatever was remembered for the drive
            rememberDisk(module, drive);
        }
        else setStatus("stHddFailed", "error", module.ccall("wasm_last_error", "string", [], []) || result);
    } catch (err) {
        console.error("Hard disk load error:", err);
        if (drives.includes(drive)) setStatus("stHddFailed", "error", file.name);
    } finally {
        // A file the controller did not take stops its worker here.
        if (worker) worker.terminate();
        if (id) module.ccall("wasm_host_file_release", null, ["number"], [id]);
        drive.ui.load.disabled = false;
    }
    pollDrives(module);
}

// The image with what the machine wrote, under the name of the file it came
// from: the visitor's own file is never changed
function saveHardDisk(module, drive) {
    const fileName = drive.file.replace(/^.*[\\/]/, "") || (drive.name + ".img");
    mkdirRecursive(module, "/tmp/save");
    const path = "/tmp/save/" + fileName;
    try { module.FS.unlink(path); } catch (e) { /* nothing left from before */ }
    const result = module.ccall("wasm_hdd_save", "number", ["string", "string"], [drive.name, path]);
    if (result !== 0) {
        setStatus("stSaveFailed", "error", result);
        return;
    }
    const data = module.FS.readFile(path);
    module.FS.unlink(path);
    downloadFile(fileName, data);
    setStatus("stDiskSaved", "", fileName);
}

// ============================================================================
// Tape recorder
// ============================================================================
//
// A small deck per tape recorder of the machine: load, rewind to either end,
// play/pause, record, sound. Where the machine drives the motor the tape starts,
// stops and winds by itself (wasm_load_machine wires that), so the state is
// polled, not assumed.

const TAPE_STOPPED = 0, TAPE_READ = 1, TAPE_FORWARD = 2, TAPE_BACK = 3;
const TAPE_PLAY = 0, TAPE_STOP = 1, TAPE_REWIND = 2, TAPE_RECORD = 3, TAPE_MUTE = 4, TAPE_TO_END = 5;

const TAPE_SYMBOL = {
    load:    "⏏︎",
    rewind:  "⏮︎",
    forward: "⏭︎",
    play:   "▶︎",
    pause:  "⏸︎",
    record: "●",
    sound:  "♪",
};

let tapes = [];
let tapeTimer = null;

function readTapes(module) {
    const text = module.ccall("wasm_tape_info", "string", [], []);
    const list = [];
    for (const line of (text || "").split("\n")) {
        if (!line) continue;
        const f = line.split("\t");
        list.push({
            name: f[0],
            mode: parseInt(f[1], 10) || 0,
            position: parseInt(f[2], 10) || 0,
            total: parseInt(f[3], 10) || 0,
            recorded: parseInt(f[4], 10) || 0,
            recordName: f[5] || "",
            files: f[6] || "",
            // The file on the tape, also one the machine's configuration put
            // there before the page had a say
            file: f[7] || "",
        });
    }
    return list;
}

function formatTime(seconds) {
    const s = Math.max(0, seconds | 0);
    return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
}

const tapeControl = (module, tape, action, value) =>
    module.ccall("wasm_tape_control", "number", ["string", "number", "number"], [tape.name, action, value || 0]);

function setupTapes(module, configKey) {
    if (tapeTimer !== null) { clearInterval(tapeTimer); tapeTimer = null; }
    const box = document.getElementById("tapes");
    box.innerHTML = "";
    tapes = readTapes(module);
    for (const tape of tapes) {
        tape.recording = false;
        tape.muted = false;
        tape.wasPlaying = false;
        tape.moved = false;
        tape.ui = buildTape(module, tape, configKey);
        box.appendChild(tape.ui.root);
    }
    renderTapes();
    if (tapes.length) tapeTimer = setInterval(() => pollTapes(module), 250);
}

function pollTapes(module) {
    const now = readTapes(module);
    for (const tape of tapes) {
        const state = now.find((t) => t.name === tape.name);
        if (!state) continue;
        if (state.file !== tape.file) tape.moved = false;
        Object.assign(tape, { mode: state.mode, position: state.position, total: state.total,
                              recorded: state.recorded, recordName: state.recordName,
                              file: state.file });
        // The end of the tape, not a stop in the middle: rewound, as the
        // desktop recorder does, so that the next play starts from the top
        if (tape.wasPlaying && tape.mode !== TAPE_READ && tape.total > 0 && tape.position >= tape.total) {
            tapeControl(module, tape, TAPE_REWIND);
            tape.position = 0;
        }
        tape.wasPlaying = tape.mode === TAPE_READ;
        if (tape.mode !== TAPE_STOPPED || tape.position !== 0) tape.moved = true;
    }
    renderTapes();
}

function buildTape(module, tape, configKey) {
    const ui = {};
    ui.block = collapsibleBlock("tape", "collapsed." + configKey + "_" + tape.name, tape.name);
    ui.root = ui.block.root;
    const body = ui.block.body;

    const head = ui.block.head;
    ui.title = element("span", "drive-title", head);
    if (tapes.length > 1) element("span", "drive-device", head).textContent = tape.name;

    const info = element("div", "tape-info", body);
    ui.name = element("span", "tape-name", info);
    ui.time = element("span", "tape-time", info);

    const row = element("div", "row tape-buttons", body);
    const button = (symbol, className) => {
        const b = element("button", className || "", row);
        b.textContent = symbol;
        return b;
    };
    ui.load = button(TAPE_SYMBOL.load);
    ui.rewind = button(TAPE_SYMBOL.rewind);
    ui.forward = button(TAPE_SYMBOL.forward);
    ui.play = button(TAPE_SYMBOL.play);
    ui.record = button(TAPE_SYMBOL.record, "tape-rec");
    ui.sound = button(TAPE_SYMBOL.sound);

    const input = element("input", "", body);
    input.type = "file";
    input.hidden = true;
    const exts = filterExtensions(tape.files);
    if (exts.length) input.accept = exts.join(",");

    ui.load.addEventListener("click", () => input.click());
    input.addEventListener("change", async () => {
        const file = input.files[0];
        if (file) await loadTape(module, tape, file);
        input.value = "";
    });

    ui.rewind.addEventListener("click", () => {
        tapeControl(module, tape, TAPE_STOP);
        tapeControl(module, tape, TAPE_REWIND);
        pollTapes(module);
    });

    ui.forward.addEventListener("click", () => {
        tapeControl(module, tape, TAPE_TO_END);
        pollTapes(module);
    });

    ui.play.addEventListener("click", () => {
        tapeControl(module, tape, tape.mode === TAPE_READ ? TAPE_STOP : TAPE_PLAY);
        pollTapes(module);
    });

    ui.record.addEventListener("click", () => {
        tape.recording = !tape.recording;
        tapeControl(module, tape, TAPE_RECORD, tape.recording ? 1 : 0);
        if (!tape.recording) saveTapeRecord(module, tape);
        pollTapes(module);
    });

    ui.sound.addEventListener("click", () => {
        tape.muted = !tape.muted;
        tapeControl(module, tape, TAPE_MUTE, tape.muted ? 1 : 0);
        renderTapes();
    });

    return ui;
}

function renderTapes() {
    for (const tape of tapes) {
        const ui = tape.ui;
        const playing = tape.mode === TAPE_READ;

        ui.title.textContent = t("tape");
        ui.block.renderHint();
        if (tape.recording) {
            ui.name.textContent = t("tapeRecording");
            ui.time.textContent = t("bytes", tape.recorded);
        } else {
            ui.name.textContent = tape.file || t("tapeEmpty");
            // Where the head is, also on a tape standing still; a cassette
            // just put in shows only its length, as on the desktop recorder
            ui.time.textContent = !tape.file ? ""
                : tape.moved ? formatTime(tape.position) + " / " + formatTime(tape.total)
                : formatTime(tape.total);
        }
        ui.name.title = tape.file;

        ui.play.textContent = playing ? TAPE_SYMBOL.pause : TAPE_SYMBOL.play;
        ui.play.classList.toggle("active", playing);
        // A machine that drives the transport winds the tape itself: its keys
        // are the ones shown pressed, as on the desktop recorder
        ui.rewind.classList.toggle("active", tape.mode === TAPE_BACK);
        ui.forward.classList.toggle("active", tape.mode === TAPE_FORWARD);
        ui.record.classList.toggle("active", tape.recording);
        ui.sound.classList.toggle("muted", tape.muted);

        ui.load.disabled = tape.recording;
        ui.rewind.disabled = !tape.file || tape.recording;
        ui.forward.disabled = !tape.file || tape.recording;
        ui.play.disabled = !tape.file || tape.recording;

        const hint = (b, key) => { b.title = t(key); b.setAttribute("aria-label", b.title); };
        hint(ui.load, "tapeLoad");
        hint(ui.rewind, "tapeRewind");
        hint(ui.forward, "tapeForward");
        hint(ui.play, playing ? "tapePause" : "tapePlay");
        hint(ui.record, tape.recording ? "tapeRecordStop" : "tapeRecord");
        hint(ui.sound, tape.muted ? "tapeUnmute" : "tapeMute");
    }
}

async function loadTape(module, tape, file) {
    try {
        const data = new Uint8Array(await file.arrayBuffer());
        // Reading the file yields to the page. The user may have switched
        // machines or started recording while it was pending.
        if (!tapes.includes(tape) || tape.recording) return;
        // The name stays as it is: a БК tape carries it in its header
        mkdirRecursive(module, "/tmp/tape");
        const path = "/tmp/tape/" + file.name;
        module.FS.writeFile(path, data);

        const result = module.ccall("wasm_tape_load", "number", ["string", "string"], [tape.name, path]);
        if (result === 0) {
            tape.file = file.name;
            tape.wasPlaying = false;
            tape.moved = false;
            setStatus("stTapeLoaded", "", file.name);
        } else if (result === -3) {
            setStatus("stTapeUnknown", "error", file.name);
        } else {
            setStatus("stTapeFailed", "error", result);
        }
    } catch (err) {
        console.error("Tape load error:", err);
        setStatus("stError", "error", err.message);
    }
    pollTapes(module);
}

// What the machine has written goes to the browser as a download, under the
// name the core suggests - its extension decides how the file is put back on
// the tape - or "tape" with the first extension the machine loads tapes from
function saveTapeRecord(module, tape) {
    const state = readTapes(module).find((s) => s.name === tape.name);
    const ext = filterExtensions(tape.files)[0] || ".bin";
    let fileName = (state && state.recordName) ? state.recordName : "tape" + ext;
    if (fileName.indexOf(".") < 0) fileName += ext;
    fileName = fileName.replace(/[\\/]/g, "_");

    mkdirRecursive(module, "/tmp/tape-out");
    const path = "/tmp/tape-out/" + fileName;
    const size = module.ccall("wasm_tape_save", "number", ["string", "string"], [tape.name, path]);
    if (size <= 0) {
        if (size === 0) setStatus("stTapeNothing", "error");
        else setStatus("stTapeSaveFailed", "error", size);
        return;
    }

    let data;
    try {
        data = module.FS.readFile(path);
        module.FS.unlink(path);
    } catch (e) {
        setStatus("stTapeSaveFailed", "error", -5);
        return;
    }
    if (data.length !== size) {
        setStatus("stTapeSaveFailed", "error", -5);
        return;
    }
    downloadFile(fileName, data);
    setStatus("stTapeSaved", "", fileName);
}

// ============================================================================
// Screen scale
// ============================================================================

const SCREEN_MIN = 100;
const SCREEN_MAX = 400;
const SCREEN_STEP = 25;

let screenScale = 200;  // percent
let screenShown = 200;  // the scale the screen is drawn with: screenScale or less, to fit the window
// The scale was picked by the user (the slider, the buttons, the address) and
// is kept: a screen with no room for it between the side columns takes the
// width of the window, and the columns go under it, as on a phone. The
// default scale is not kept - the screen is made smaller to fit between the
// columns, or a machine of 480 lines would stack them on a full HD display
let screenChosen = false;

// An aspect mode given in the address stands in for the saved one until the
// user picks one from the list
let aspectFromUrl = urlParams.aspect;

function aspectMode() {
    if (aspectFromUrl !== null) return aspectFromUrl;
    return aspectId(settings.get("aspect", "")) || "4x3";
}

// The same for the filtering
let filterFromUrl = urlParams.filter;

function filterMode() {
    if (filterFromUrl !== null) return filterFromUrl;
    return filterId(settings.get("filter", "")) || "none";
}

// Filtering "Sharp". The core draws into #canvas, which is hidden then; every
// new frame is copied into #canvas-sharp enlarged by whole numbers without
// filtering, and the browser brings that one to the size on the page with its
// linear filter - so only the fraction of the scale is smoothed and a stroke
// one pixel wide comes out the same width everywhere. The copy is made only
// when the core has put a frame: putImageData of its context is wrapped, and
// getContext() hands out that same object every time
const sharpScreen = { active: false, dirty: false, raf: 0 };
let framesHooked = false;

// Marks a new frame for whichever copy is running
function hookFrames() {
    if (framesHooked) return;
    const ctx = document.getElementById("canvas").getContext("2d");
    const put = ctx.putImageData.bind(ctx);
    ctx.putImageData = (...args) => {
        put(...args);
        sharpScreen.dirty = true;
        crtScreen.dirty = true;
    };
    framesHooked = true;
}

// Filtering "Picture tube": every new frame of #canvas goes into a texture of
// #canvas-crt, a WebGL canvas of the size on the page in device pixels, drawn
// by the same shader as the desktop's OpenGL renderer - keep the two alike
// (crtFragmentShaderSrc in src/renderers/GLWidget.cpp). Each scan line is a
// beam with a flat top and a steep edge, a little wider where it is brighter,
// then a light aperture grille. The core tells how many lines the beam draws
// (canvas.ecatScanLines): a machine that doubles its lines in the raster
// still gets one beam per line of its own
const CRT_VERTEX = `
    attribute vec2 position;
    attribute vec2 texCoord;
    varying vec2 vTexCoord;
    void main() {
        gl_Position = vec4(position, 0.0, 1.0);
        vTexCoord = texCoord;
    }
`;

const CRT_FRAGMENT = `
    #ifdef GL_FRAGMENT_PRECISION_HIGH
    precision highp float;
    #else
    precision mediump float;
    #endif
    varying vec2 vTexCoord;
    uniform sampler2D tex;
    uniform vec2 texSize;
    uniform vec2 outSize;
    uniform float scanLines;

    vec3 texel(float x, float line) {
        vec2 uv = vec2((x + 0.5) / texSize.x, (line + 0.5) / scanLines);
        vec3 c = texture2D(tex, uv).rgb;
        return c * c;
    }

    vec3 row(float line) {
        float x = vTexCoord.x * texSize.x - 0.5;
        float x0 = floor(x);
        float f = x - x0;
        float sharp = max(outSize.x / texSize.x, 1.0);
        f = clamp((f - 0.5) * sharp + 0.5, 0.0, 1.0);
        return mix(texel(max(x0, 0.0), line), texel(min(x0 + 1.0, texSize.x - 1.0), line), f);
    }

    vec3 beam(vec3 c, float d) {
        vec3 w = mix(vec3(0.30), vec3(0.40), sqrt(c));
        vec3 x = vec3(d) / w;
        x *= x;
        return c * exp(-x * x);
    }

    //The centre of a scan line, in screen pixels from the top, put on the
    //centre of a pixel: at two pixels a line, both pixels of it would
    //otherwise lie half a pixel off the centre and come out alike - no lines
    float lineCentre(float line, float ppl) {
        return floor((line + 0.5) * ppl) + 0.5;
    }

    vec3 lineAt(float line, float py, float ppl) {
        if (line < 0.0 || line > scanLines - 1.0) return vec3(0.0);
        return beam(row(line), abs(py - lineCentre(line, ppl)) / ppl);
    }

    void main() {
        float ppl = outSize.y / scanLines;
        float py = vTexCoord.y * outSize.y;
        float l = floor(py / ppl);
        vec3 c = lineAt(l - 1.0, py, ppl) + lineAt(l, py, ppl) + lineAt(l + 1.0, py, ppl);

        float m = mod(floor(gl_FragCoord.x), 3.0);
        vec3 mask = vec3(0.88);
        if (m < 0.5) mask.r = 1.0; else if (m < 1.5) mask.g = 1.0; else mask.b = 1.0;
        c *= mask * 1.75;

        vec3 plain = texel(floor(vTexCoord.x * texSize.x), floor(vTexCoord.y * scanLines));
        float strength = clamp((ppl - 1.75) / 0.25, 0.0, 1.0);
        c = mix(plain, c, strength);
        gl_FragColor = vec4(sqrt(c), 1.0);
    }
`;

// failed: no WebGL or the shader does not build - the mode then shows the
// plain picture
const crtScreen = { active: false, dirty: false, raf: 0, gl: null, failed: false, uniforms: null };

function crtSetup(dst) {
    if (crtScreen.gl || crtScreen.failed) return crtScreen.gl !== null;
    const gl = dst.getContext("webgl", { alpha: false, antialias: false, depth: false });
    if (!gl) {
        crtScreen.failed = true;
        return false;
    }
    const shader = (type, text) => {
        const s = gl.createShader(type);
        gl.shaderSource(s, text);
        gl.compileShader(s);
        return gl.getShaderParameter(s, gl.COMPILE_STATUS) ? s : null;
    };
    const vs = shader(gl.VERTEX_SHADER, CRT_VERTEX);
    const fs = shader(gl.FRAGMENT_SHADER, CRT_FRAGMENT);
    const prog = gl.createProgram();
    if (vs && fs) {
        gl.attachShader(prog, vs);
        gl.attachShader(prog, fs);
        gl.linkProgram(prog);
    }
    if (!vs || !fs || !gl.getProgramParameter(prog, gl.LINK_STATUS)) {
        crtScreen.failed = true;
        return false;
    }
    gl.useProgram(prog);

    // The texture takes the raster top row first, so t = 0 is the top
    const vbo = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, vbo);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([
        -1, -1, 0, 1,
         1, -1, 1, 1,
        -1,  1, 0, 0,
         1,  1, 1, 0,
    ]), gl.STATIC_DRAW);
    const pos = gl.getAttribLocation(prog, "position");
    const tc = gl.getAttribLocation(prog, "texCoord");
    gl.enableVertexAttribArray(pos);
    gl.vertexAttribPointer(pos, 2, gl.FLOAT, false, 16, 0);
    gl.enableVertexAttribArray(tc);
    gl.vertexAttribPointer(tc, 2, gl.FLOAT, false, 16, 8);

    // A raster of any size: WebGL 1 takes a texture that is not a power of
    // two only without mipmaps and with the edges clamped
    const tex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, tex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);

    crtScreen.uniforms = {
        texSize: gl.getUniformLocation(prog, "texSize"),
        outSize: gl.getUniformLocation(prog, "outSize"),
        scanLines: gl.getUniformLocation(prog, "scanLines"),
    };
    crtScreen.gl = gl;
    return true;
}

function drawCrtFrame() {
    crtScreen.raf = requestAnimationFrame(drawCrtFrame);
    if (!crtScreen.dirty) return;
    crtScreen.dirty = false;
    const src = document.getElementById("canvas");
    const dst = document.getElementById("canvas-crt");
    const gl = crtScreen.gl;
    const u = crtScreen.uniforms;
    gl.viewport(0, 0, dst.width, dst.height);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, src);
    // A count that does not divide the rows (a frame of a new size whose
    // lines have not come yet) is taken as the rows themselves
    const rows = src.height;
    const asked = src.ecatScanLines | 0;
    const lines = (asked > 0 && asked <= rows && rows % asked === 0) ? asked : rows;
    gl.uniform2f(u.texSize, src.width, rows);
    gl.uniform2f(u.outSize, dst.width, dst.height);
    gl.uniform1f(u.scanLines, lines);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
}

function copySharpFrame() {
    sharpScreen.raf = requestAnimationFrame(copySharpFrame);
    if (!sharpScreen.dirty) return;
    sharpScreen.dirty = false;
    const src = document.getElementById("canvas");
    const dst = document.getElementById("canvas-sharp");
    const ctx = dst.getContext("2d");
    ctx.imageSmoothingEnabled = false;
    ctx.drawImage(src, 0, 0, dst.width, dst.height);
}

function sizeCanvases(width, height) {
    const src = document.getElementById("canvas");
    src.style.width = width + "px";
    src.style.height = height + "px";
    const dst = document.getElementById("canvas-sharp");
    const crt = document.getElementById("canvas-crt");
    let mode = filterMode();
    if (mode === "crt" && !crtSetup(crt)) mode = "none";
    src.classList.toggle("filter-linear", mode === "linear");

    if (mode !== "sharp" && sharpScreen.active) {
        cancelAnimationFrame(sharpScreen.raf);
        sharpScreen.active = false;
    }
    if (mode !== "crt" && crtScreen.active) {
        cancelAnimationFrame(crtScreen.raf);
        crtScreen.active = false;
    }
    dst.hidden = mode !== "sharp";
    crt.hidden = mode !== "crt";
    src.hidden = mode === "sharp" || mode === "crt";

    if (mode === "crt") {
        hookFrames();
        // Device pixels: the beams and the mask are drawn per pixel of the
        // screen, a canvas the browser enlarged further would smear them.
        // Assigning the size clears the canvas, so only when it changes
        const dpr = window.devicePixelRatio || 1;
        const w = Math.max(1, Math.round(width * dpr));
        const h = Math.max(1, Math.round(height * dpr));
        if (crt.width !== w) crt.width = w;
        if (crt.height !== h) crt.height = h;
        crt.style.width = width + "px";
        crt.style.height = height + "px";
        crtScreen.dirty = true;
        if (!crtScreen.active) {
            crtScreen.active = true;
            crtScreen.raf = requestAnimationFrame(drawCrtFrame);
        }
        return;
    }
    if (mode !== "sharp") return;

    hookFrames();

    // The whole part of the scale, per axis. The margin is for sizes that come
    // in fractions of a layout pixel: 1023.99 device pixels over a raster 512
    // wide are still two of them, not one
    const dpr = window.devicePixelRatio || 1;
    const kx = Math.max(1, Math.floor(width * dpr / src.width + 0.01));
    const ky = Math.max(1, Math.floor(height * dpr / src.height + 0.01));
    // Assigning the size clears the canvas, so only when it changes
    if (dst.width !== src.width * kx) dst.width = src.width * kx;
    if (dst.height !== src.height * ky) dst.height = src.height * ky;
    dst.style.width = width + "px";
    dst.style.height = height + "px";

    // The last frame is drawn again at once: a machine that stands still puts
    // no new one, and the canvas may just have been cleared
    sharpScreen.dirty = true;
    if (!sharpScreen.active) {
        sharpScreen.active = true;
        sharpScreen.raf = requestAnimationFrame(copySharpFrame);
    }
}

// shown is the scale the screen is drawn with: the chosen one, or less when
// the window has no room for it
function updateScreenScaleUi(shown = screenScale) {
    const range = document.getElementById("screen-scale");
    range.value = shown;
    paintRange(range);
    document.getElementById("screen-scale-value").textContent =
        t(shown < screenScale ? "screenPercentFit" : "percent", shown);
    document.getElementById("screen-minus").disabled = screenStep(shown, -1) === null;
    document.getElementById("screen-plus").disabled = screenStep(shown, +1) === null;
    document.getElementById("aspect").value = aspectMode();
    document.getElementById("filter").value = filterMode();
}

// The room the screen column has: the window less the side columns, the gaps
// and the padding of the page. Stacked one above another the screen has the
// width of the window and no limit in height - the page scrolls. Either one
// can be asked for whatever the layout is now: side by side both side columns
// take the width of the wider one, and stacked each keeps its own, so the
// wider of the two is the width of a side track in both
function screenRoom(stacked) {
    const app = document.getElementById("app");
    const style = getComputedStyle(app);
    const padX = parseFloat(style.paddingLeft) + parseFloat(style.paddingRight);
    const padY = parseFloat(style.paddingTop) + parseFloat(style.paddingBottom);
    let width = document.documentElement.clientWidth - padX;
    if (!stacked) {
        const gap = parseFloat(style.columnGap) || 0;
        width -= 2 * Math.max(document.getElementById("col-left").offsetWidth,
                              document.getElementById("col-right").offsetWidth) + 2 * gap;
    }
    let height = stacked ? Infinity : window.innerHeight - padY;
    // The margins and the border of the wrap round the screen
    const wrap = getComputedStyle(document.getElementById("canvas-wrap"));
    width -= parseFloat(wrap.paddingLeft) + parseFloat(wrap.paddingRight)
           + parseFloat(wrap.borderLeftWidth) + parseFloat(wrap.borderRightWidth);
    height -= parseFloat(wrap.paddingTop) + parseFloat(wrap.paddingBottom)
            + parseFloat(wrap.borderTopWidth) + parseFloat(wrap.borderBottomWidth);
    return { width: width, height: height };
}

// The size of the screen on the page at a scale (a fraction)
function screenSize(canvasW, canvasH, scale) {
    // A CSS pixel is not a pixel of the screen: under the display scaling of
    // Windows (125%, 150%) or a zoomed page one of them is 1.25 or 1.5 device
    // pixels, and a raster line drawn over 2.5 of them is rounded to 2 or 3 -
    // lines of uneven height, as if scaled by a fraction
    const dpr = window.devicePixelRatio || 1;
    // Device pixels per pixel of the raster, a whole number near the scale asked for
    const whole = Math.max(1, Math.round(scale * dpr));
    let width, height;

    switch (aspectMode()) {
        case "1x1":
            // Square pixels, each a whole number of device pixels on both axes
            width = canvasW * whole / dpr;
            height = canvasH * whole / dpr;
            break;
        case "square":
            // A square screen: the height as in 4:3, the width equal to it
            height = Math.round(canvasH * scale);
            width = height;
            break;
        default:
            // 4:3, the way the desktop renderers do it: the height is the lines
            // of the raster times the scale and the width follows from it
            // (render_w = sx * ss * ps, render_h = sy * ss). A machine that
            // changes only its horizontal resolution - the БК between colour and
            // monochrome - keeps its size; stretching the height of a wide
            // raster instead made it jump. Whole CSS pixels: a fractional size
            // would smear the edges of the picture
            width = Math.round(canvasH * 4 / 3 * scale);
            height = Math.round(canvasH * scale);
            break;
    }
    return { width: width, height: height };
}

// The scale the screen is drawn with: the one chosen, stepped down until the
// screen fits the room it has. A screen of 480 lines at the default 200% was
// wider than the window and pushed the drives column out of sight; a screen
// of 200 lines keeps its 200%. Never below the smallest step - a window too
// narrow even for that scrolls
function fittedScale(canvasW, canvasH, room) {
    let scale = screenScale;
    while (scale > SCREEN_MIN && !screenFits(canvasW, canvasH, scale, room)) scale -= SCREEN_STEP;
    return scale;
}

function screenFits(canvasW, canvasH, scale, room) {
    const size = screenSize(canvasW, canvasH, scale / 100);
    return size.width <= room.width && size.height <= room.height;
}

// The scale the buttons go to from the one shown (dir = -1 or +1): the nearest
// step that really changes the size of the screen and, going up, still fits
// the width of the window; null when there is none. Past the room between the
// side columns the columns go under the screen (setScreenScale), so only the
// window itself stops the plus. A step past what fits only raised the chosen
// scale out of sight - the screen stood still, and the minus then had to walk
// all those steps back before anything moved. Square pixels round the scale
// to whole device pixels, so neighbouring steps can give one size
function screenStep(shown, dir) {
    const canvas = document.getElementById("canvas");
    const canvasW = canvas.width, canvasH = canvas.height;
    const next = shown + dir * SCREEN_STEP;
    if (next < SCREEN_MIN || next > SCREEN_MAX) return null;
    if (canvasW === 0 || canvasH === 0) return next;

    const room = screenRoom(true);
    const now = screenSize(canvasW, canvasH, shown / 100);
    for (let scale = next; scale >= SCREEN_MIN && scale <= SCREEN_MAX; scale += dir * SCREEN_STEP) {
        const size = screenSize(canvasW, canvasH, scale / 100);
        if (dir > 0 && size.width > room.width) return null;
        if (size.width !== now.width || size.height !== now.height) return scale;
    }
    return null;
}

function stepScreenScale(dir) {
    const scale = screenStep(screenShown, dir);
    if (scale !== null) setScreenScale(scale);
}

function updateCanvasSize() {
    const canvas = document.getElementById("canvas");
    const canvasW = canvas.width;
    const canvasH = canvas.height;
    if (canvasW === 0 || canvasH === 0) {
        screenShown = screenScale;
        updateScreenScaleUi();
        return;
    }

    if (embedMode) {
        // Fit even a frame smaller than the raster. Keep the backing canvas
        // at native resolution and size all filter outputs in CSS pixels.
        const aspect = aspectMode();
        const ratio = aspect === "1x1" ? canvasW / canvasH : aspect === "square" ? 1 : 4 / 3;
        const width = Math.min(window.innerWidth, window.innerHeight * ratio);
        sizeCanvases(width, width / ratio);
        return;
    }

    // A chosen scale with no room between the side columns stacks the columns
    // while it does not fit there: a narrower window keeps the size of the
    // screen and changes the layout instead. A larger window, or a smaller
    // screen of another machine, puts them back side by side. A phone stacks
    // them by itself, in its own order
    document.getElementById("app").classList.toggle("stacked", screenChosen && !stackedQuery.matches
        && !screenFits(canvasW, canvasH, screenScale, screenRoom(false)));

    const shown = fittedScale(canvasW, canvasH, screenRoom(layoutStacked()));
    screenShown = shown;
    updateScreenScaleUi(shown);
    const size = screenSize(canvasW, canvasH, shown / 100);
    sizeCanvases(size.width, size.height);

    // A keyboard that follows the screen follows it here
    layoutKeyboard();
}

// devicePixelRatio changes with the zoom of the page and when the window moves
// to a screen of another scale; the query matches only the ratio it was made
// for, so it is made anew after every change
function watchPixelRatio() {
    const query = window.matchMedia("(resolution: " + window.devicePixelRatio + "dppx)");
    const changed = () => {
        query.removeEventListener("change", changed);
        updateCanvasSize();
        watchPixelRatio();
    };
    query.addEventListener("change", changed);
}

function setScreenScale(value) {
    screenScale = clamp(Math.round(value / SCREEN_STEP) * SCREEN_STEP, SCREEN_MIN, SCREEN_MAX);
    settings.set("screenScale", screenScale);
    screenChosen = true;
    updateCanvasSize();
}

function setupCanvasScaling() {
    const canvas = document.getElementById("canvas");
    const range = document.getElementById("screen-scale");

    // Before the slider the scale was a whole multiple kept under "scale". A
    // scale from the address wins, and is saved only once the slider moves
    const saved = parseInt(settings.get("screenScale", ""), 10);
    const multiple = parseInt(settings.get("scale", ""), 10);
    const value = urlParams.scale !== null ? urlParams.scale
        : !isNaN(saved) ? saved : (!isNaN(multiple) ? multiple * 100 : 200);
    screenScale = clamp(Math.round(value / SCREEN_STEP) * SCREEN_STEP, SCREEN_MIN, SCREEN_MAX);
    screenChosen = urlParams.scale !== null || !isNaN(saved) || !isNaN(multiple);

    range.addEventListener("input", () => setScreenScale(parseInt(range.value, 10)));
    releaseFocus(range);
    document.getElementById("screen-minus").addEventListener("click", () => stepScreenScale(-1));
    document.getElementById("screen-plus").addEventListener("click", () => stepScreenScale(+1));

    const aspect = document.getElementById("aspect");
    aspect.addEventListener("change", () => {
        aspectFromUrl = null;
        settings.set("aspect", aspect.value);
        updateCanvasSize();
    });
    releaseFocus(aspect);

    const filter = document.getElementById("filter");
    filter.addEventListener("change", () => {
        filterFromUrl = null;
        settings.set("filter", filter.value);
        updateCanvasSize();
    });
    releaseFocus(filter);

    new MutationObserver(updateCanvasSize).observe(canvas, { attributes: true, attributeFilter: ["width", "height"] });
    // The room of the screen changes with the window and with the side
    // columns, which another machine fills differently (its drives)
    window.addEventListener("resize", updateCanvasSize);
    if (!embedMode && typeof ResizeObserver !== "undefined") {
        const sides = new ResizeObserver(() => updateCanvasSize());
        sides.observe(document.getElementById("col-left"));
        sides.observe(document.getElementById("col-right"));
    }
    watchPixelRatio();
    updateCanvasSize();
}

// ============================================================================
// Audio context activation
// ============================================================================

let audioActivated = false;

function unlockAudio() {
    audioActivated = true;
    if (window.miniaudio && window.miniaudio.devices) {
        for (let i = 0; i < window.miniaudio.devices.length; i++) {
            let dev = window.miniaudio.devices[i];
            if (dev && dev.webaudio) {
                dev.webaudio.resume();
            }
        }
    }
}

// A machine that starts by itself - named in the address or left from the
// previous visit - would run before the page has had a click or a key press,
// and until then the browser keeps its sound off: whatever the machine plays
// first, the start-up beep of an Агат, is lost for good. So such a machine
// waits, its files already loaded, behind a curtain asking for the click. A
// page that has had one already - a machine picked from the list - goes on at
// once, and so does a browser that cannot say, as the page did before.
function waitForActivation(title) {
    if (embedMode) return Promise.resolve(); // sound unlocks on the first gesture
    const active = navigator.userActivation ? navigator.userActivation.hasBeenActive : audioActivated;
    if (active) return Promise.resolve();

    const overlay = document.getElementById("overlay");
    document.getElementById("overlay-machine").textContent = title;
    overlay.classList.remove("hidden");

    return new Promise((resolve) => {
        const go = () => {
            overlay.removeEventListener("click", go);
            document.removeEventListener("keydown", go, true);
            overlay.classList.add("hidden");
            unlockAudio();
            resolve();
        };
        // A tap ends in a click as well. Any key will do, and it goes on to
        // the machine as usual - there is none running yet to take it
        overlay.addEventListener("click", go);
        document.addEventListener("keydown", go, true);
    });
}

function setupAudioActivation() {
    document.addEventListener("keydown", unlockAudio);
    document.addEventListener("mousedown", unlockAudio);
    document.addEventListener("touchstart", unlockAudio);
}

// ============================================================================
// Initialization
// ============================================================================

// The module is downloaded by the page and compiled from the bytes, not with
// the WebAssembly.instantiateStreaming() the runtime would use: that one tells
// nothing until it is done. Here every step is named for the startup watcher,
// so a load that hangs says whether it is the network or the compiler - an
// iPhone behind a VPN that cut every response after a few dozen kilobytes
// showed "downloading 35 KB", where streaming had only ever said "loading".
// The module object is handed on: the runtime posts it to the thread workers
async function instantiateWasmBytes(url, imports, startup) {
    startup.wasm("downloading");
    const response = await fetch(url, { credentials: "same-origin" });
    if (!response.ok) throw new Error(url + ": HTTP " + response.status);

    let bytes;
    if (response.body && response.body.getReader) {
        const reader = response.body.getReader();
        const chunks = [];
        let size = 0;
        for (;;) {
            const { done, value } = await reader.read();
            if (done) break;
            chunks.push(value);
            size += value.length;
            startup.wasm("downloading " + Math.round(size / 1024) + " KB");
        }
        bytes = new Uint8Array(size);
        let at = 0;
        for (const chunk of chunks) { bytes.set(chunk, at); at += chunk.length; }
    } else {
        bytes = new Uint8Array(await response.arrayBuffer());
    }

    startup.wasm("compiling " + Math.round(bytes.length / 1024) + " KB");
    const module = await WebAssembly.compile(bytes);
    startup.wasm("instantiating");
    const instance = await WebAssembly.instantiate(module, imports);
    startup.wasm("compiled");
    return { instance, module };
}

// EmuModule() settles only once every thread worker has loaded the module, and
// the runtime passes no failure on the way: a worker whose script does not
// load, a rejection inside the runtime itself. The page would wait forever with
// nothing to show for it, so here such a failure ends the wait, and a wait that
// goes on reports what it is still waiting for. A slow network is not taken for
// a failure: the message changes, the load goes on
function watchStartup() {
    const NativeWorker = window.Worker;
    const started = Date.now();
    const workers = { created: 0, loaded: 0 };
    // How far the load got, for a report from a device with no console at hand
    const stage = { wasm: "loading", error: "" };
    const details = () => "wasm " + stage.wasm
        + ", workers " + workers.loaded + "/" + workers.created
        + ", isolated " + window.crossOriginIsolated
        + (stage.error ? ", " + stage.error : "");

    let fail;
    const failed = new Promise((resolve, reject) => { fail = reject; });
    const failWith = (what) => fail(new Error(what + " (" + details() + ")"));

    window.Worker = function (url, options) {
        const worker = new NativeWorker(url, options);
        workers.created++;
        worker.addEventListener("message", (e) => {
            if (e.data && e.data.cmd === "loaded") workers.loaded++;
        });
        worker.addEventListener("error", (e) => failWith("worker: " + (e.message || "script error")));
        worker.addEventListener("messageerror", () => failWith("worker: message error"));
        return worker;
    };
    window.Worker.prototype = NativeWorker.prototype;

    const onRejection = (e) => {
        const reason = e.reason;
        failWith(String((reason && reason.message) || reason));
    };
    window.addEventListener("unhandledrejection", onRejection);

    const timer = setInterval(() => {
        const seconds = Math.round((Date.now() - started) / 1000);
        if (seconds >= 10) setStatus("stWasmWaiting", "loading", seconds, details());
    }, 5000);

    return {
        failed,
        // The last complaint of the runtime, shown with the rest
        note(text) { stage.error = String(text); },
        // What instantiateWasmBytes() is doing
        wasm(text) { stage.wasm = text; },
        fail(e) { failWith(String((e && e.message) || e)); },
        stop() {
            window.Worker = NativeWorker;
            window.removeEventListener("unhandledrejection", onRejection);
            clearInterval(timer);
        },
    };
}

// ============================================================================
// Versions of the files
// ============================================================================

// Every file of the package keeps its name from build to build, so the page
// asks for it with the hash of its content: build-wasm ends with
// stamp_release.py, which writes manifest.json ({version, build, files: {path:
// hash}}), puts the hashes into the addresses of the two scripts of index.html
// and the build into its <meta name="ecat-build">. An address changes exactly
// when the content does, and a browser cannot mix an old ecat3.wasm with a new
// ecat3.js, or an old .bundle with a new machines.json, out of its cache.
// A page that was not stamped (shell.html copied by hand) asks for the plain
// names, as before
let packageFiles = {};

function versioned(path) {
    const hash = packageFiles[path];
    return hash ? path + "?h=" + hash : path;
}

// Reads the manifest past every cache and compares its build with that of the
// page. A different one means the page itself came out of the cache: it is
// loaded again by an address with b=<build> in it, which no cache has seen,
// and the rest of the address (the machine, the scale) goes along. Only once:
// a page that comes back old even then (a proxy that ignores the query) runs
// with the files of the manifest, the newest ones there are. Answers whether
// the page is leaving, and the version of the package for the footer
async function checkBuild() {
    const meta = document.querySelector('meta[name="ecat-build"]');
    const pageBuild = meta ? meta.content : "";
    if (!pageBuild) return { reload: false, version: "" };

    let manifest;
    try {
        const resp = await fetch("manifest.json?t=" + Date.now(), { cache: "no-store" });
        if (!resp.ok) throw new Error(resp.status + " " + resp.statusText);
        manifest = await resp.json();
    } catch (err) {
        // The scripts are stamped already, the rest goes by the plain names
        console.warn("eCat3: no manifest.json:", (err && err.message) || err);
        return { reload: false, version: "" };
    }

    if (manifest.build !== pageBuild) {
        const q = new URLSearchParams(location.search);
        if (q.get("b") !== manifest.build) {
            q.set("b", manifest.build);
            location.replace(location.pathname + "?" + q.toString().replace(/%2C/g, ",") + location.hash);
            return { reload: true, version: "" };
        }
        console.warn("eCat3: the page is of build " + pageBuild + ", the server has " + manifest.build);
    }
    packageFiles = manifest.files || {};
    return { reload: false, version: String(manifest.version || "") };
}

async function initEcat() {
    let selectEl = document.getElementById("machine-select");

    const build = await checkBuild();
    if (build.reload) return;

    // Before the language: it renders the hints of the blocks
    setupPageBlocks();
    applyLanguage(detectLanguage());
    setupLanguageSelect();
    setupDiskSettings();
    for (const range of document.querySelectorAll('input[type="range"]')) paintRange(range);
    setupAudioActivation();
    setupCanvasScaling();
    setupKeyboardSize();
    setupLinkButton();

    // The version of the package, from the VERSION file through the manifest.
    // A page without it shows none
    if (/^[0-9A-Za-z.+-]{1,32}$/.test(build.version)) {
        const el = document.getElementById("version");
        el.textContent = "eCat3 v" + build.version;
        el.hidden = false;
    }

    // Load machines manifest
    setStatus("stListLoading", "loading");

    // The translations of the device options come along; a page without them
    // still works, in English
    const optionTexts = fetch(versioned("device_options.json"))
        .then(resp => resp.ok ? resp.json() : {})
        .then(table => { DEVICE_OPTION_TEXT = table || {}; })
        .catch(() => {});

    let machines;
    try {
        let resp = await fetch(versioned("machines.json"));
        machines = await resp.json();
    } catch (err) {
        setStatus("stListFailed", "error", err.message);
        return;
    }
    await optionTexts;

    // Populate dropdown; the placeholder is translated with the rest of the page
    selectEl.innerHTML = "";
    const placeholder = element("option", "", selectEl);
    placeholder.value = "";
    placeholder.dataset.i18n = "selectMachine";
    placeholder.textContent = t("selectMachine");
    // The manifest lists the machines family by family, in the order of the
    // desktop chooser; each family becomes a group of the list
    let group = null;
    for (let m of machines) {
        if (m.family && (group === null || group.dataset.type !== m.type)) {
            group = element("optgroup", "", selectEl);
            group.label = m.family;
            group.dataset.type = m.type;
        }
        const opt = element("option", "", m.family ? group : selectEl);
        opt.value = m.id;
        opt.textContent = m.name;
    }

    // [TapeFiles] says how a tape file of every extension goes onto the tape;
    // package_machines.py copies it out of deploy/.ecat.ini, the desktop defaults
    let tapeFiles = "";
    try {
        const resp = await fetch(versioned("tapefiles.ini"));
        if (resp.ok) tapeFiles = await resp.text();
    } catch (e) {
        // No tape will load then; everything else works
    }

    const iniText = [
        "[Core]",
        "",
        "[Video]",
        "scale=2",
        "ratio=1",
        "filtering=0",
        "",
        tapeFiles
    ].join("\n");

    // The core runs in threads, and memory shared between them exists only on
    // a cross-origin isolated page. Without it EmuModule() never settles: the
    // memory cannot be posted to the thread workers, and the runtime loses that
    // rejection (a DataCloneError in the console, nothing on the page). An
    // iPhone opening the page at http://192.168.… is exactly that case
    if (!window.crossOriginIsolated) {
        if (!window.isSecureContext) setStatus("stNotSecure", "error", location.origin);
        else setStatus("stNotIsolated", "error");
        return;
    }

    // Initialize WASM module
    setStatus("stWasmLoading", "loading");
    // EmuModule() does its synchronous part - the shared memory, the thread
    // workers - in this same task, so without a frame in between a start that
    // fails right there would leave the message about the machine list on the
    // screen. rAF alone never fires in a background tab, hence the timeout
    await new Promise((resolve) => {
        requestAnimationFrame(() => setTimeout(resolve, 0));
        setTimeout(resolve, 100);
    });

    let module;
    const startup = watchStartup();
    try {
        module = await Promise.race([startup.failed, EmuModule({
            ecatThreads: mcpMode ? 4 : 3, // reserve the extra MCP worker only on demand
            print: (text) => console.log("eCat3:", text),
            printErr: (text) => { console.error("eCat3:", text); startup.note(text); },
            // The module is instantiated by the page, see instantiateWasmBytes().
            // The runtime waits for receiveInstance and has no failure path of
            // its own here, so a failure ends the wait through the watcher
            instantiateWasm: (imports, receiveInstance) => {
                instantiateWasmBytes(versioned("ecat3.wasm"), imports, startup)
                    .then((r) => receiveInstance(r.instance, r.module))
                    .catch((e) => startup.fail(e));
                return {};
            },
            // The emulator reads its ini once, when main() creates it, so the
            // file has to be there before main() runs - a write afterwards is
            // never seen by the core
            preRun: [(m) => m.FS.writeFile("/ecat.ini", iniText)],
        })]);
    } catch (err) {
        setStatus("stWasmFailed", "error", (err && err.message) || String(err));
        return;
    } finally {
        startup.stop();
    }

    // Create required FS directories
    mkdirRecursive(module, "/computers");
    mkdirRecursive(module, "/data");
    mkdirRecursive(module, "/software");
    mkdirRecursive(module, "/tmp");


    setupKeyboard(module);
    setupMouse(module);
    setupInfoDialog(module);

    selectEl.disabled = mcpMode;
    setStatus("stReady", "");

    // auto: the machine starts by itself, not by the user's choice, and waits
    // for the first click or key press before it runs
    const startMachine = async (machine, remember = true, auto = false) => {
        // A machine picked from the list takes the place of a downloaded one
        if (urlOption) { urlOption.remove(); urlOption = null; }
        currentLoadUrl = null;
        currentPlatform = null;
        selectEl.value = machine.id;
        selectEl.disabled = true;
        currentMachine = machine;
        document.getElementById("btn-info").disabled = false;
        const ok = await loadMachine(module, machine.cfg_path, machine.bundle_url, machine.data_bundle_url || null,
                                     auto ? () => waitForActivation(machine.name) : null);
        selectEl.disabled = mcpMode;

        // Remembered only once it runs, so that the next visit starts it again;
        // a machine that fails to start is not brought back. One named in the
        // address is not the user's own choice and leaves the saved one alone
        if (remember) {
            if (ok) settings.set("machine", machine.id);
            else if (settings.get("machine", "") === machine.id) settings.set("machine", "");
        }
        return ok;
    };

    // A machine that is not in this build at all, downloaded by the address:
    // index.html?load=https://host/game.ext.zip. The page fetches that
    // configuration extension, puts it into the emulator's filesystem and
    // starts it like any other machine. Two things have to hold: the base
    // configuration it extends is one of the machines of this build, because
    // only that bundle carries the .cfg and the ROMs, and the server of the
    // file allows the download from this page (CORS) - the page is
    // cross-origin isolated, and a file without those headers never reaches
    // it. Whatever fails is said in the status line and the list of machines
    // is left as it is, so the visitor can still pick a machine by hand
    const startUrlMachine = async (url) => {
        const name = urlMachineFile(url);
        if (!name) {
            setStatus("stLoadName", "error", url);
            return false;
        }

        setStatus("stLoadFetching", "loading", name);
        let bytes;
        try {
            const resp = await fetch(url);
            if (!resp.ok) throw new Error(resp.status + " " + resp.statusText);
            bytes = new Uint8Array(await resp.arrayBuffer());
        } catch (err) {
            setStatus("stLoadFailed", "error", name, (err && err.message) || String(err));
            return false;
        }

        return startMachineFile(name, bytes, url);
    };

    // The launch script runs on with the machine, and a command of it that
    // failed (a disk image the drive does not take) is known when it ends: the
    // program did not start, while the machine goes on with what it has. The
    // paths of the page's filesystem say nothing to the visitor: the program
    // goes by its name. A machine picked meanwhile ends the watch ("")
    const watchLaunch = (name, path) => {
        const timer = setInterval(() => {
            const result = module.ccall("wasm_launch_result", "string", [], []);
            if (result === "running") return;
            clearInterval(timer);
            if (!result) return;
            const message = result.split(path).join(name).replace(/\/tmp\/ecat3-cache\/launch\/[^\/]+\//g, "");
            setStatus("stPlatformError", "error", name, coreMessage(message));
        }, 250);
    };

    // A program by its platform: index.html?platform=БК0010&load=<program>,
    // the way a catalog of software starts one. The program goes into the
    // filesystem of the emulator, the table of platforms and the launch
    // scripts beside it, and the core answers which machine of this build the
    // launch script names. That machine starts as if picked from the list, and
    // wasm_load_machine() runs the launch with it. As with load= alone, the
    // server of the program has to allow the download (CORS)
    const startPlatform = async (platform, url) => {
        if (!url) {
            setStatus("stPlatformFile", "error", platform);
            return false;
        }
        let name = "";
        try {
            name = decodeURIComponent(new URL(url, location.href).pathname.split("/").pop() || "");
        } catch (e) {
            name = "";
        }
        if (!/^[^\\/:*?"<>|]+$/.test(name)) {
            setStatus("stPlatformName", "error", url);
            return false;
        }

        setStatus("stLoadFetching", "loading", name);
        let bytes;
        try {
            const resp = await fetch(url);
            if (!resp.ok) throw new Error(resp.status + " " + resp.statusText);
            bytes = new Uint8Array(await resp.arrayBuffer());
        } catch (err) {
            setStatus("stLoadFailed", "error", name, (err && err.message) || String(err));
            return false;
        }
        const path = "/tmp/load/" + name;
        try {
            await fetchAndMount(module, LAUNCH_BUNDLE, "/launch");
            mkdirRecursive(module, "/tmp/load");
            module.FS.writeFile(path, bytes);
        } catch (err) {
            setStatus("stError", "error", (err && err.message) || String(err));
            return false;
        }

        const cfg = module.ccall("wasm_platform_prepare", "string", ["string", "string"], [platform, path]);
        if (!cfg) {
            // An unknown platform, a type it does not run, an archive with
            // nothing to run in it: the core says which
            const message = module.ccall("wasm_last_error", "string", [], []);
            setStatus("stPlatformError", "error", name,
                      message ? coreMessage(message.split(path).join(name)) : platform);
            return false;
        }
        const machine = machines.find((m) => (m.cfg_path || "").toLowerCase() === cfg.toLowerCase());
        if (!machine) {
            setStatus("stPlatformMachine", "error", platform, cfg.replace(/^\/computers\//, ""));
            return false;
        }
        // Not remembered: the next visit without an address starts the machine
        // of the visitor's own choice, not the catalog's
        let ok = false;
        platformLaunching = true;
        try {
            ok = await startMachine(machine, false, true);
        } finally {
            platformLaunching = false;
        }
        if (ok) {
            currentPlatform = { platform: platform, url: url };
            watchLaunch(name, path);
        }
        return ok;
    };

    // Everything of that which does not care where the bytes came from: the
    // address above, or a file picked on this computer, which has no address
    // at all and therefore leaves the link button with the machine alone
    startMachineFile = async (name, bytes, url = null) => {
        // In a directory of its own: the files an extension names are looked
        // for beside it before anywhere else, and an .ext.zip is unpacked by
        // the core into its cache
        const path = "/tmp/load/" + name;
        try {
            if (bytes !== null) {
                mkdirRecursive(module, "/tmp/load");
                module.FS.writeFile(path, bytes);
            }
        } catch (err) {
            setStatus("stError", "error", (err && err.message) || String(err));
            return false;
        }

        // A saved state carries the whole machine, so nothing has to be found
        // in this build first - and the one way a load= address fails today,
        // "the base machine is not here", cannot happen to it
        const selfContained = module.ccall("wasm_machine_selfcontained", "number", ["string"], [path]) !== 0;

        // Otherwise the bundle of the base machine has to be unpacked before
        // the core looks for the .cfg, so the base is asked for first -
        // reading the extension alone, without loading anything
        let machine = null;
        if (!selfContained) {
            const base = module.ccall("wasm_machine_base", "string", ["string"], [path]);
            if (!base) {
                // Not even readable as an extension: the core says why
                const message = module.ccall("wasm_last_error", "string", [], []);
                setStatus("stMachineError", "error", message ? coreMessage(message.split(path).join(name)) : name);
                return false;
            }
            machine = machines.find((m) => (m.cfg_path || "").toLowerCase() === base.toLowerCase());
            // A variant that used to be a whole .cfg and is an extension now:
            // an extension written against the old name loads on top of it,
            // as on the desktop (cfg_or_ext() in config_ext.cpp)
            if (!machine && /\.cfg$/i.test(base)) {
                const asExt = base.replace(/\.cfg$/i, ".ext").toLowerCase();
                machine = machines.find((m) => (m.cfg_path || "").toLowerCase() === asExt);
            }
            if (!machine) {
                setStatus("stLoadBase", "error", name, base);
                return false;
            }
        }

        // It is in no list, so it gets a line of its own at the top: the name
        // is then visible, and another machine can still be chosen. The line
        // of the file opened before it goes - one at a time, and a file button
        // can be used again and again
        if (urlOption) { urlOption.remove(); urlOption = null; }
        urlOption = element("option", "");
        urlOption.value = URL_MACHINE_ID;
        urlOption.textContent = name;
        selectEl.insertBefore(urlOption, selectEl.firstChild);
        selectEl.value = URL_MACHINE_ID;
        selectEl.disabled = true;

        // The description is that of the base machine: the downloaded file
        // carries none the page could reach, and the .md beside a .cfg is not
        // named in the manifest - only an extension of the build has one. A
        // saved state has no base and therefore no description at all
        currentMachine = machine
            ? { id: machine.id, name: name, cfg_path: path,
                md_path: machine.md_path || machine.cfg_path.replace(MACHINE_SUFFIX, ".md") }
            : { id: URL_MACHINE_ID, name: name, cfg_path: path, md_path: null };
        currentLoadUrl = url;
        document.getElementById("btn-info").disabled = !currentMachine.md_path;
        // The shared data bundle is small, always there, and covers a state
        // written by hand that leans on a charmap of the installation
        const dataBundle = machine ? (machine.data_bundle_url || null)
                                   : (machines.find((m) => m.data_bundle_url) || {}).data_bundle_url || null;
        // The line and the curtain name the machine as the list does, not by
        // the file: known only once the base is unpacked, since the core reads
        // an extension through it - which is where this is called
        const option = urlOption;
        const loaded = currentMachine;
        const named = () => {
            const title = module.ccall("wasm_machine_title", "string", ["string"], [path]);
            if (title) {
                option.textContent = title;
                loaded.name = title;
            }
            if (!mcpMode) return waitForActivation(title || name);
        };
        const ok = await loadMachine(module, path, machine ? machine.bundle_url : null, dataBundle, named);
        selectEl.disabled = mcpMode;
        return ok;
    };

    // Machine selection handler
    selectEl.addEventListener("change", async () => {
        let machine = machines.find(m => m.id === selectEl.value);
        if (machine) await startMachine(machine);
    });

    // Control buttons
    document.getElementById("btn-reset").addEventListener("click", () => {
        module.ccall("wasm_reset", null, ["number"], [0]);
    });

    document.getElementById("btn-power").addEventListener("click", () => {
        module.ccall("wasm_reset", null, ["number"], [1]);
    });

    setupVolume(module);
    setupSampleRate(module);
    setupKeyRemap(module);
    setupSpeed(module);
    setupFrameBlending(module);
    setupPersistence(module);

    if (mcpMode) {
        await fetchAndMount(module, LAUNCH_BUNDLE, "/launch");
        mkdirRecursive(module, "/tmp/load");
        // McpSession has already expanded PLATFORM and queued the commands
        // following MACHINE. Keep all browser work on the main thread.
        module.ecatLoad = async (config) => {
            let error = "";
            try {
                let ok;
                if (config.startsWith("/tmp/load/") && OUTSIDE_MACHINE_SUFFIX.test(config)) {
                    const name = config.slice("/tmp/load/".length);
                    if (!validUploadName(name) || !module.FS.analyzePath(config).exists)
                        throw new Error("Unknown uploaded machine: " + config);
                    ok = await startMachineFile(name, null);
                } else {
                    const path = config.replace(/\\/g, "/").replace(/^\/computers\//i, "").toLowerCase();
                    const match = (p) => machines.find(m => m.cfg_path.toLowerCase() === "/computers/" + p);
                    const machine = match(path) || match(path.replace(/\.cfg$/, ".ext"));
                    if (!machine) throw new Error("Unknown machine: " + config);
                    ok = await startMachine(machine, false);
                }
                if (!ok) error = t(statusState.key, ...statusState.args);
            } catch (err) {
                error = err.message || String(err);
            }
            sendMcpString(module, "wasm_mcp_loaded", error);
        };
        return module;
    }

    // The machine named in the address, otherwise the one of the previous
    // visit, starts by itself - after the first click or key press, so that
    // the browser lets it be heard from the very beginning. A machine
    // downloaded by the address comes before both, and when it fails nothing
    // else is started in its place: the visitor is told why and picks a
    // machine himself
    let started = false;
    if (urlParams.platform !== null) {
        // The platform names the machine itself: there is no machine= with it
        started = await startPlatform(urlParams.platform, urlParams.load);
    } else if (urlParams.load !== null) {
        started = await startUrlMachine(urlParams.load);
    } else {
        let first = null;
        let remember = true;
        if (urlParams.machine !== null) {
            first = findMachine(machines, urlParams.machine);
            remember = false;
            if (!first) setStatus("stUrlMachine", "error", urlParams.machine);
        } else {
            first = machines.find((m) => m.id === settings.get("machine", "")) || null;
        }
        if (first) started = await startMachine(first, remember, true);
    }
    if (started && urlParams.keyboard && !embedMode) {
        // Every load closes the panel, so it is opened after this one. A
        // machine without a drawing has no button, and nothing opens
        const button = document.getElementById("btn-keyboard");
        if (!button.hidden && !button.disabled && document.getElementById("kbd-panel").hidden) button.click();
    }
}

// ccall's "string" argument uses the small WASM stack. A batch of script
// commands can exceed it. Both entry points copy their argument on receipt.
function sendMcpString(module, entry, text) {
    const ptr = module.stringToNewUTF8(text);
    try { module.ccall(entry, null, ["number"], [ptr]); }
    finally { module._free(ptr); }
}

// A program is referred to by this name in quoted script arguments.
function validUploadName(name) {
    return typeof name === "string" && name !== "." && name !== ".." &&
        /^[^\\/:*?"<>|\x00-\x1f]+$/.test(name);
}

function setupMcp(startup) {
    const ready = startup.then(module => {
        if (!module) throw new Error(t(statusState.key, ...statusState.args));
        return module;
    });
    // One outstanding call per emulator, like the stdio transport. Keep the
    // queue usable after a rejected call and order file writes with scripts.
    let tail = Promise.resolve();
    function enqueue(fn) {
        const job = tail.then(() => ready).then(fn);
        tail = job.catch(() => {});
        return job;
    }
    function upload(name, data) {
        return enqueue(async module => {
            if (!validUploadName(name)) throw new Error("Invalid upload name");
            // Accept objects from the embedding window's realm too.
            const buffer = data && typeof data.arrayBuffer === "function" ? await data.arrayBuffer() : data;
            let bytes;
            if (ArrayBuffer.isView(buffer))
                bytes = new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.byteLength);
            else if (Object.prototype.toString.call(buffer) === "[object ArrayBuffer]")
                bytes = new Uint8Array(buffer);
            else throw new TypeError("Expected a Blob, ArrayBuffer or typed array");
            const path = "/tmp/load/" + name;
            module.FS.writeFile(path, bytes);
            return path;
        });
    }
    function request(message) {
        return enqueue(module => new Promise((resolve, reject) => {
            const json = JSON.stringify(message);
            if (!json) throw new TypeError("Expected a JSON-RPC request");
            module.ecatReply = (reply, error) => {
                module.ecatReply = null;
                try {
                    if (error) throw new Error(error);
                    resolve(reply ? JSON.parse(reply) : null);
                } catch (err) { reject(err); }
            };
            sendMcpString(module, "wasm_mcp_request", json);
        }));
    }
    let id = 0;
    async function call(name, args = {}) {
        const reply = await request({ jsonrpc: "2.0", id: ++id, method: "tools/call",
                                      params: { name, arguments: args } });
        if (reply.error) throw new Error(reply.error.message);
        const result = reply.result;
        if (result.isError) throw new Error(result.content[0].text);
        return result;
    }
    window.ecat = Object.freeze({
        ready: () => ready.then(() => undefined),
        upload, request, call,
        run: async (commands, timeout_ms) => (await call("ecat_run", { commands, timeout_ms })).content[0].text
    });

    // Only the actual parent can drive this frame. A deployment may pin a
    // different trusted origin in its own HTML, never via a URL parameter.
    const parentOrigin = document.querySelector('meta[name="ecat-parent-origin"]')?.content || location.origin;
    const embedded = window.parent !== window && /^https?:\/\/[^/]+$/.test(parentOrigin);
    if (embedded) {
        window.addEventListener("message", async event => {
            if (event.source !== window.parent || event.origin !== parentOrigin) return;
            const msg = event.data;
            if (!msg || (msg.type !== "ecat.request" && msg.type !== "ecat.upload")) return;
            const reply = { type: "ecat.reply", id: msg.id };
            try {
                reply.result = msg.type === "ecat.upload" ? await upload(msg.name, msg.data)
                                                         : await request(msg.request);
            } catch (err) { reply.error = err.message || String(err); }
            window.parent.postMessage(reply, parentOrigin);
        });
    }
    ready.then(() => {
        if (embedded) window.parent.postMessage({ type: "ecat.ready" }, parentOrigin);
    }).catch(err => {
        setStatus("stError", "error", err.message);
        if (embedded) window.parent.postMessage({ type: "ecat.error", error: err.message }, parentOrigin);
    });
}

const startup = document.readyState === "loading"
    ? new Promise(resolve => document.addEventListener("DOMContentLoaded", resolve, { once: true })).then(initEcat)
    : initEcat();
if (mcpMode) setupMcp(startup);
