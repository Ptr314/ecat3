// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Browser MCP transport, iframe and first-clock launch regression tests

const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const {chromium} = require("playwright-core");
const root = new URL(process.argv[2] || "http://localhost:8080/");
const read = name => fs.readFileSync(path.join(__dirname, name), "utf8").trim();

async function checkScreen(frame, selector, width, height) {
    await frame.waitForFunction(({selector, width, height}) => {
        const box = document.querySelector(selector).getBoundingClientRect();
        return box.width === width && box.height === height &&
            box.x === (innerWidth - width) / 2 && box.y === (innerHeight - height) / 2;
    }, {selector, width, height});
    assert.deepEqual(await frame.evaluate(() => {
        const ui = document.querySelectorAll("#col-left,#col-right,#kbd-row,#footer,#overlay,canvas");
        return Array.from(ui).filter(el => el.getClientRects().length).map(el => "#" + el.id);
    }), [selector]);
    assert.ok(await frame.evaluate(() => document.documentElement.scrollWidth === innerWidth &&
        document.documentElement.scrollHeight === innerHeight));
}

async function check(page) {
    const errors = [];
    page.on("pageerror", e => { errors.push(e.message); console.error(e); });
    await page.goto(root.href);
    assert.equal(await page.evaluate(() => typeof window.ecat), "undefined");
    assert.ok(await page.locator("#col-left").isVisible());
    await page.evaluate(() => {
        const frame = document.createElement("iframe");
        window.messages = [];
        window.addEventListener("message", e => {
            if (e.source === frame.contentWindow && e.origin === location.origin) messages.push(e.data);
        });
        frame.id = "player";
        frame.style.border = "0";
        frame.src = "?embed=1&mcp=1&aspect=4x3&scale=400";
        document.body.append(frame);
    });
    await page.waitForFunction(() => messages.length);
    assert.deepEqual(await page.evaluate(() => messages.shift()), {type: "ecat.ready"});
    const result = await page.evaluate(async bytes => {
        const child = document.querySelector("#player").contentWindow;
        const api = child.ecat;
        await api.ready();
        const reply = await api.request({jsonrpc: "2.0", id: 7, method: "tools/list"});
        const notification = await api.request({jsonrpc: "2.0", method: "notifications/initialized"});
        // Longer than the Emscripten stack used by ccall for string arguments.
        const ping = await api.request({jsonrpc: "2.0", id: 8, method: "ping",
                                        params: {text: "x".repeat(128 * 1024)}});
        const data = new Uint8Array(bytes).buffer;
        child.postMessage({type: "ecat.upload", id: 1, name: "тест.bin", data}, location.origin, [data]);
        return [reply.result.tools.map(t => t.name), notification, ping.id];
    }, Array.from(fs.readFileSync(path.join(__dirname, "files/bk-platform.bin"))));
    assert.ok(result[0].includes("ecat_run"));
    assert.deepEqual(result.slice(1), [null, 8]);
    await page.waitForFunction(() => messages.length);
    const file = await page.evaluate(() => messages.shift());
    assert.equal(file.result, "/tmp/load/тест.bin");
    const commands = read("scripts/platform-bk0010-bin.ecat").split(/\r?\n/)
        .filter(line => /^(PLATFORM|WAIT|LOG)/.test(line)).join("\n")
        .replace("../files/bk-platform.bin", file.result);
    await page.evaluate(commands => {
        const child = document.querySelector("#player").contentWindow;
        child.postMessage({type: "ecat.request", id: 2, request: {
            jsonrpc: "2.0", id: 9, method: "tools/call",
            params: {name: "ecat_run", arguments: {commands}}
        }}, location.origin);
    }, commands);
    await page.waitForFunction(() => messages.length);
    const reply = await page.evaluate(() => messages.shift());
    assert.equal(reply.id, 2);
    assert.equal(reply.result.id, 9);
    const log = reply.result.result.content[0].text;
    assert.ok(log.includes(read("expected/platform-bk0010-bin.txt")), log);
    const frame = page.frames().find(f => f.parentFrame());
    await checkScreen(frame, "#canvas", 200, 150); // default 300 x 150 iframe
    await page.locator("#player").evaluate(el => { el.width = 800; el.height = 700; });
    await checkScreen(frame, "#canvas", 800, 600);
    const image = await frame.evaluate(async () => (await ecat.call("ecat_screenshot")).content[0]);
    assert.equal(image.mimeType, "image/png");
    assert.ok(image.data.startsWith("iVBOR"));
    await assert.rejects(frame.evaluate(() => ecat.run("WAIT _3000", 10)), /timeout/);
    await frame.evaluate(() => ecat.call("ecat_cancel"));
    await assert.rejects(frame.evaluate(() => ecat.upload("../bad", new Uint8Array())), /Invalid upload/);
    await assert.rejects(frame.evaluate(() => ecat.run('MACHINE "missing.cfg"')), /Unknown machine/);
    const status = await frame.evaluate(async text => {
        const file = await ecat.upload("variant.ext", new Blob([text + "\n"]));
        await ecat.call("ecat_machine", {config: file});
        const wait = ecat.run("WAIT _300");
        const timer = new Promise(resolve => setTimeout(() => resolve("timer"), 20));
        const first = await Promise.race([wait, timer]);
        const status = await ecat.call("ecat_status");
        await wait;
        return [first, status.content[0].text];
    }, read("files/ext-bk-fdd-empty.ext"));
    assert.equal(status[0], "timer");
    assert.match(status[1], /variant\.ext\nloaded: yes\narmed: yes/);
    // URL launch without MCP must run immediately, even without a click.
    await frame.goto(new URL("?embed=1&machine=Agat-7&filter=sharp&aspect=square&kbd=1", root).href);
    await frame.waitForFunction(() => statusState.key === "stRunning");
    assert.equal(await frame.evaluate(() => typeof window.ecat), "undefined");
    await checkScreen(frame, "#canvas-sharp", 700, 700);
    assert.deepEqual(errors, []);
}

// Give the catalog a separate origin without requiring a second HTTP server.
async function checkParent(page) {
    page.on("console", msg => {
        if (["error", "warning"].includes(msg.type())) console.warn(msg.text());
    });
    page.on("requestfailed", req => console.warn(req.url(), req.failure()));
    const catalog = new URL(root);
    catalog.port = root.port === "18081" ? "18082" : "18081";
    await page.route(catalog.href, route => route.fulfill({
        contentType: "text/html",
        headers: {"Cross-Origin-Opener-Policy": "same-origin",
                  "Cross-Origin-Embedder-Policy": "require-corp"},
        body: '<iframe allow="cross-origin-isolated"></iframe>'
    }));
    const player = new URL("?mcp=1", root);
    await page.route(player.href, async route => {
        const response = await route.fetch();
        const meta = '<meta name="ecat-parent-origin" content="' + catalog.origin + '">';
        await route.fulfill({response,
            headers: {...response.headers(), "cross-origin-resource-policy": "cross-origin",
                      "content-security-policy": "frame-ancestors " + catalog.origin},
            body: (await response.text()).replace("</head>", meta + "</head>")});
    });
    await page.goto(catalog.href);
    await page.evaluate(url => {
        const frame = document.querySelector("iframe");
        const origin = new URL(url).origin;
        window.replies = [];
        window.addEventListener("message", e => {
            if (e.source !== frame.contentWindow || e.origin !== origin) return;
            if (e.data.type === "ecat.ready") {
                frame.contentWindow.postMessage({type: "ecat.request", id: 10,
                    request: {jsonrpc: "2.0", id: 11, method: "ping"}}, origin);
            } else replies.push(e.data);
        });
        frame.src = url;
    }, player.href);
    await page.waitForFunction(() => replies.length, null, {timeout: 15000});
    assert.deepEqual(await page.evaluate(() => replies), [
        {type: "ecat.reply", id: 10, result: {jsonrpc: "2.0", id: 11, result: {}}}
    ]);
}

async function checkHardDisk(page) {
    await page.goto(new URL("embedding/bk-smk.html", root).href);
    const checkBoot = async () => {
        await page.waitForFunction(() => !document.querySelector("#restart").disabled);
        assert.equal(await page.locator("#status").innerText(), "Диск подключён");
        const log = await page.evaluate(() => document.querySelector("#player").contentWindow.ecat.run(
            "SPEED MAX\nWAIT _8000\nSPEED 1\nLOG hdd.volatile\nLOG hdd.geometry\nLOG hdd.reads"));
        assert.match(log, /\[hdd\.volatile\] &0*1\b/);
        for (const line of read("expected/boot-bk0011m-smk-hdi.txt").split(/\r?\n/)) {
            if (line.startsWith("[hdd.")) assert.ok(log.includes(line), log);
        }
    };
    await checkBoot();
    await page.locator("#file").setInputFiles(path.join(__dirname, "files/bk-smk-hdd-tail.hdi"));
    await checkBoot();
    assert.equal(await page.locator("#name").innerText(), "bk-smk-hdd-tail.hdi");
}

async function main() {
    const browser = await chromium.launch({channel: process.env.CHROME_CHANNEL || "chrome"});
    const timer = setTimeout(() => browser.close(), 65000);
    try {
        const page = await browser.newPage();
        await check(page);
        await checkHardDisk(page);
        await checkParent(page);
        console.log("WASM MCP OK");
    } finally {
        clearTimeout(timer);
        await browser.close();
    }
}

main().catch(err => { console.error(err); process.exitCode = 1; });
