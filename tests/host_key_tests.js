// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Mikhail Revzin <p3.141592653589793238462643@gmail.com>
// Part of the eCat3 project: https://github.com/Ptr314/ecat3
// Description: Browser host keyboard regression checks

// Run: node tests/host_key_tests.js (no browser or npm dependencies).
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
const source = fs.readFileSync(path.join(__dirname, '../src/wasm/ecat_wasm.js'), 'utf8');
const documentEvents = {}, windowEvents = {};
const context = {
    console, URLSearchParams, location:{search:''}, document: {readyState: 'loading',
        addEventListener: (name, fn) => {documentEvents[name] = fn;},
        getElementById: () => ({open: false})},
    window: {matchMedia: () => ({matches:false,addEventListener(){}}), addEventListener: (name, fn) => {windowEvents[name] = fn;}},
};
vm.createContext(context);
vm.runInContext(source + '\nthis.translate = translateKeyEvent; this.setup = setupKeyboard;', context);
let checks = 0;
function eq(actual, expected) {assert.equal(actual, expected); ++checks;}
function event(code, key, shiftKey=false) {
    return {code,key,shiftKey, ctrlKey:false,altKey:false,metaKey:false,repeat:false,
        target:{tagName:'CANVAS'},defaultPrevented:false,preventDefault(){this.defaultPrevented=true;}};
}
const codes = ['Digit1','Digit2','Digit3','Digit4','Digit5','Digit6','Digit7','Digit8','Digit9','Digit0',
    'Minus','Equal','BracketLeft','BracketRight','Backslash','Semicolon','Quote','Backquote','Comma','Period','Slash','IntlBackslash'];
const base = '1234567890-=[]\\;\'`,./\\';
const shift = '!@#$%^&*()_+{}|:"~<>?|';
for (let i=0;i<codes.length;i++) for (const text of [base[i], '\u0436','\u042d']) {
    eq(context.translate(event(codes[i],text)),base.charCodeAt(i));
    eq(context.translate(event(codes[i],text,true)),shift.charCodeAt(i));
}
for (const letter of 'ABCDEFGHIJKLMNOPQRSTUVWXYZ') for (const text of [letter,'\u0439','\u0444']) {
    eq(context.translate(event('Key'+letter,text)),letter.charCodeAt(0));
    eq(context.translate(event('Key'+letter,text,true)),letter.charCodeAt(0));
}
for(let i=0;i<10;i++) eq(context.translate(event('Numpad'+i,'Home')), (48+i)|0x20000000);
eq(context.translate(event('NumpadDecimal',',')),46|0x20000000);
eq(context.translate(event('NumpadEqual','=')),61|0x20000000);
eq(context.translate(event('NumpadComma',',')),46|0x20000000);
eq(context.translate(event('ArrowLeft','ArrowLeft')),0x1000012);
eq(context.translate(event('NumpadEnter','Enter')),0x1000005);
eq(context.translate(event('','?')),63);
eq(context.translate(event('Unidentified','\u0436')),null);
const sent = [];
let loaded = true;
context.setup({ccall: (name, result, types, args) => {
    if (!loaded) return 0;
    sent.push(args);
    return 1;
}});
function down(e){documentEvents.keydown(e);}
function up(e){documentEvents.keyup(e);}
down(event('Digit2','"',true));
up(event('Digit2','2')); // Shift and layout changed before release.
eq(sent[0][0],64); eq(sent[1][0],64); eq(sent[1][2],0);
down(event('KeyA','\u0444'));
const repeat=event('KeyA','\u0444'); repeat.repeat=true; down(repeat);
eq(sent.length,3);
windowEvents.blur(); eq(sent[3][0],65); eq(sent[3][2],0);
const input=event('KeyB','\u0438');input.target.tagName='INPUT';down(input);
eq(input.defaultPrevented,false); up(input); eq(sent.length,4);

// Browser dialogs and their autorepeats must not take focus from the machine.
for (const code of ['KeyO','KeyP','KeyS','KeyF']) {
    const e = event(code,code.slice(-1));
    e.ctrlKey=true;
    const before=sent.length;
    down(e); eq(e.defaultPrevented,true);
    const again={...e,repeat:true,defaultPrevented:false};
    down(again); eq(again.defaultPrevented,true);
    e.target.tagName='SELECT';
    up(e); eq(sent.length,before+2);
    eq(sent[before][0],code.charCodeAt(3)); eq(sent[before+1][2],0);
}
const before=sent.length;
for (const code of ['Minus','Equal','Digit0','NumpadAdd']) {
    const zoom=event(code,'+'); zoom.ctrlKey=true;
    down(zoom); up(zoom); eq(zoom.defaultPrevented,false);
}
loaded=false;
const save=event('KeyS','s'); save.ctrlKey=true;
down(save); eq(save.defaultPrevented,false);
loaded=true;
up(save); eq(sent.length,before);
console.log(`${checks} browser keyboard checks passed`);
