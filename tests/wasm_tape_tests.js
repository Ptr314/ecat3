// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Browser tape recording and download regression checks

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const {chromium} = require('playwright-core');

// Launch the existing guest writers through PLATFORM at the first clock.
// Wait for the page to load a cassette and press Record. The BT writers
// control the motor themselves and need the head at the start of the tape.
function launchBundle(test, input) {
    const source = fs.readFileSync(path.join(__dirname, 'scripts', test + '.ecat'), 'utf8');
    const start = source.indexOf('COMMAND tape.load("../files/' + input + '")');
    const end = source.indexOf('COMMAND tape.save(', start);
    assert.ok(start >= 0 && end > start, 'Missing tape writer in ' + test);
    const writer = source.slice(start, end);
    const prepare = input.endsWith('.tap') ? ['COMMAND memcfg.set($00,$D8)']
                                           : ['COMMAND tape.record(0)', 'COMMAND tape.rewind()'];
    const script = [
        source.match(/^MACHINE .+/m)[0], 'WAIT 1500', 'WAITFOR tape.recording == 1, 30000',
        ...prepare, ...writer.match(/^COMMAND (ram\.set|cpu\.setreg)\(.+/gm), ''
    ].join('\n');
    const entry = (name, text) => {
        const size = Buffer.alloc(4);
        size.writeUInt32LE(Buffer.byteLength(text));
        return Buffer.concat([Buffer.from(name + '\0'), size, Buffer.from(text)]);
    };
    return Buffer.concat([entry('platforms.cfg', 'probe : platform {\n    bin = writer.ecat\n}\n'),
                          entry('writer.ecat', script), Buffer.alloc(1)]);
}

async function check(browser, test, input, reference) {
    const expected = fs.readFileSync(path.join(__dirname, 'expected', reference));
    const page = await browser.newPage();
    page.setDefaultTimeout(15000);
    const errors = [];
    page.on('pageerror', err => errors.push(err.message));
    page.on('console', msg => { if (msg.type() === 'error') console.error(msg.text()); });
    try {
        const launch = launchBundle(test, input);
        await page.route('**/bundles/launch.bundle*', route => route.fulfill({body: launch}));
        await page.route('**/probe.bin', route => route.fulfill({body: 'probe'}));
        const url = new URL(process.argv[2] || 'http://localhost:8080/');
        url.search = 'lang=en&platform=probe&load=probe.bin';
        await page.goto(url.href);
        await page.locator('#overlay:visible, #tapes .tape-rec').waitFor();
        if (await page.locator('#overlay').isVisible()) await page.locator('#overlay').click();
        async function load(name, buffer) {
            await page.locator('#tapes input[type=file]').setInputFiles({
                name, mimeType: 'application/octet-stream', buffer
            });
            await page.waitForFunction(name => statusState.key === 'stTapeLoaded' &&
                tapes[0].file === name && !tapes[0].mode && !tapes[0].recorded, name);
        }
        await load(input, fs.readFileSync(path.join(__dirname, 'files', input)));
        const record = page.locator('#tapes .tape-rec');
        await record.click();
        await page.waitForFunction(size => tapes[0].recorded === size, expected.length);
        if (input.endsWith('.tap')) {
            // Make the actual MEMFS open fail once by putting a directory at
            // the output path. Stopping without new pulses must allow a retry.
            await page.evaluate(() => {
                const save = saveTapeRecord;
                saveTapeRecord = (module, tape) => {
                    saveTapeRecord = save;
                    const dir = '/tmp/tape-out/' + tape.recordName;
                    mkdirRecursive(module, dir);
                    try { save(module, tape); } finally { module.FS.rmdir(dir); }
                };
            });
            await record.click();
            assert.deepEqual(await page.evaluate(() => [statusState.key, tapes[0].recorded]),
                             ['stTapeSaveFailed', expected.length]);
            await record.click();
        }
        const [saved] = await Promise.all([page.waitForEvent('download'), record.click()]);
        assert.equal(await page.evaluate(() => tapes[0].recorded), 0);
        assert.equal(saved.suggestedFilename(), input);
        const data = fs.readFileSync(await saved.path());
        assert.deepEqual(data, expected);
        await load('reload' + path.extname(input), data);
        // Even the 25-byte BT must play. Read both button states immediately
        // because playback can finish before the next 250 ms timer tick.
        assert.deepEqual(await page.evaluate(() => {
            const tape = tapes[0];
            tape.ui.play.click();
            const playing = tape.mode;
            tape.ui.play.click();
            return [playing, tape.mode];
        }), [1, 0]);
        if (input.endsWith('.tap')) {
            await page.getByRole('button', {name: 'Rewind to the beginning'}).click();
            await page.getByRole('button', {name: 'Play', exact: true}).click();
            await load('replacement.bt', fs.readFileSync(path.join(__dirname, 'files/unior-test.bt')));
        }
        assert.deepEqual(errors, []);
        console.log(test, 'OK', data.length);
    } catch (err) {
        console.error(test, await page.locator('#status').textContent(), await page.evaluate(() =>
            tapes.map(({mode, file, recorded, recording}) => ({mode, file, recorded, recording}))), err.message);
        process.exitCode = 1;
    } finally {
        await page.close();
    }
}

async function main() {
    const browser = await chromium.launch({channel: process.env.CHROME_CHANNEL || 'chrome'});
    try {
        await check(browser, 'work-unior-tape-save', 'unior-test.bt', 'work-unior-tape-save.bt');
        await check(browser, 'work-argo-tape-write', 'unior-blank.bt', 'work-argo-tape-write.bt');
        await check(browser, 'work-argo-zx', 'zx-blank.tap', 'work-argo-zx-save.tap');
    } finally {
        await browser.close();
    }
}

main().catch(err => { console.error(err); process.exitCode = 1; });
