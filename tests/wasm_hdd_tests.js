// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Mount, read and remount a local HDI through the browser file picker

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {chromium} = require('playwright-core');

async function main() {
    const browser = await chromium.launch({channel: process.env.CHROME_CHANNEL || 'chrome'});
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ecat-hdd-'));
    const file = path.join(dir, 'worker.hdi');
    try {
        // IDENTIFY followed by 4 cylinders, 2 heads, 32 sectors per track.
        // Include data beyond the first 64 KiB cached during attachment.
        const image = Buffer.alloc((1 + 4 * 2 * 32) * 512);
        image.writeUInt16LE(4, 2);
        image.writeUInt16LE(2, 6);
        image.writeUInt16LE(32, 12);
        image.write('last sector', image.length - 512);
        fs.writeFileSync(file, image);

        const page = await browser.newPage();
        page.setDefaultTimeout(15000);
        const url = new URL(process.argv[2] || 'http://localhost:8080/');
        url.search = 'lang=en&machine=BK-0011M-smk512';
        await page.goto(url.href);
        const hdd = page.locator('.drive:has(.drive-note)');
        await page.locator('#overlay:visible, .drive-note').first().waitFor({state: 'attached'});
        if (await page.locator('#overlay').isVisible()) await page.locator('#overlay').click();
        await hdd.locator('.drive-head').click();
        const eject = hdd.getByRole('button', {name: 'Eject', exact: true});
        for (let i = 0; i < 2; i++) {
            // Passing a path exercises delivery of a disk-backed File to the worker.
            await hdd.locator('input[type=file]').setInputFiles(file);
            await page.waitForFunction(() => statusState.key !== 'stDiskLoading');
            assert.equal(await page.evaluate(() => statusState.key), 'stDiskLoaded',
                         await page.locator('#status').textContent());
            assert.equal(await hdd.locator('.drive-file').textContent(), '(worker.hdi)');
            const [saved] = await Promise.all([page.waitForEvent('download'),
                hdd.getByRole('button', {name: 'Save', exact: true}).click()]);
            assert.deepEqual(fs.readFileSync(await saved.path()), image);
            await eject.click();
            assert.ok(await eject.isDisabled());
        }
        console.log('BK-0011M-smk512 HDI OK');
    } finally {
        await browser.close();
        fs.unlinkSync(file);
        fs.rmdirSync(dir);
    }
}

main().catch(err => { console.error(err); process.exitCode = 1; });
