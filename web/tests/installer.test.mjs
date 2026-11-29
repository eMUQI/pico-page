import { readFileSync } from 'node:fs';
import { webcrypto, createHash } from 'node:crypto';
import vm from 'node:vm';
import assert from 'node:assert/strict';
import test from 'node:test';
import { installMessages } from '../src/install-messages.js';

const source = readFileSync(new URL('../src/components/InstallPage.astro', import.meta.url), 'utf8');
const script = source.match(/<script>([\s\S]*?)<\/script>/)[1]
  .replace('Promise.all([import("esptool-js"), import("spark-md5")])', 'Promise.resolve(fixtureModules)');
const image = new Uint8Array([1, 2, 3, 4]);
const sha256 = createHash('sha256').update(image).digest('hex');

function page(fetch, { locale = 'zh-Hans', checksum = sha256, eraseFailure = false, writeFailure = false, copyFailure = false, connectionFailure = false,
  onChoose = async () => {}, onErase = async () => {}, onWrite = async () => {}, onRestart = async () => {}, onRelease = async () => {} } = {}) {
  const elements = new Map();
  const el = (name) => {
    if (!elements.has(name)) elements.set(name, {
      hidden: false, textContent: '', value: '', style: {},
      parentElement: { dataset: {}, attributes: {},
        setAttribute(name, value) { this.attributes[name] = String(value); },
        removeAttribute(name) { delete this.attributes[name]; },
      }, handlers: {},
      addEventListener(type, handler) { this.handlers[type] = handler; },
      focus() {}, select() { this.selected = true; },
    });
    return elements.get(name);
  };
  let choosers = 0, erases = 0, writes = 0, releases = 0, copied;
  const fixtureModules = [{
    ESPLoader: class {
      IS_STUB = true;
      chip = { CHIP_NAME: 'ESP32-S3' };
      async main() { if (connectionFailure) throw new Error('Connection failed'); }
      async detectFlashSize() { return '16MB'; }
      async getSecurityInfo() { return { flashCryptCnt: 0, parsedFlags: { SECURE_BOOT_EN: false } }; }
      async after() {}
      async writeReg() { await onRestart(); }
      async eraseFlash() {
        erases++;
        if (eraseFailure) throw new Error('Erase failed');
        await onErase();
      }
      async writeFlash(options) {
        writes++;
        if (writeFailure) throw new Error('Serial failure');
        await onWrite(options);
      }
    },
    Transport: class {
      constructor(device) { this.device = device; }
      async disconnect() { releases++; await onRelease(this.device); }
    },
  }, { default: { ArrayBuffer: { hash() { return 'md5'; } } } }];
  const card = {
    dataset: {
      phase: 'idle',
      url: 'https://user:secret@example.com/firmware.bin?token=private#fragment',
      version: '0.3.0',
      sha256: checksum,
      messages: JSON.stringify(installMessages[locale].client),
    },
    querySelector: (selector) => el(selector.match(/data-el="([^"]+)"/)[1]),
    querySelectorAll: () => [],
  };
  const context = {
    document: { querySelector: () => card, querySelectorAll: () => [] },
    navigator: { serial: { async requestPort() {
      await onChoose(++choosers);
      return { connected: true };
    } }, userAgent: 'Test browser', clipboard: { async writeText(text) {
      if (copyFailure) throw new Error('Clipboard unavailable');
      copied = text;
    } } },
    fixtureModules,
    window: { dispatchEvent() {} }, addEventListener() {}, CustomEvent: class {},
    fetch, crypto: webcrypto, performance, URL, Uint8Array,
    console: { error() {} },
  };
  vm.runInNewContext(script, context);
  return { el, card, install: () => el('install').handlers.click(),
    connect: () => el('connect').handlers.click(),
    disconnect: () => el('disconnect').handlers.click(),
    reconnect: () => el('retry').handlers.click(),
    confirmInstall() {
      el('confirm').checked = true;
      el('confirm').handlers.change();
    },
    copy: () => el('copy-diagnostics').handlers.click(),
    get choosers() { return choosers; }, get releases() { return releases; },
    get erases() { return erases; }, get writes() { return writes; }, get copied() { return copied; } };
}

async function readyPage(fetch, options) {
  const installer = page(fetch, options);
  await installer.connect();
  installer.confirmInstall();
  return installer;
}
const response = (status, body = image) => new Response(body, { status,
  headers: { 'x-cos-request-id': 'test-request-123' } });
const report = (p) => p.el('diagnostic-text').value;

for (const [locale, status, title, failedStage] of [
  ['zh-Hant', '下載未完成', '下載請求遭拒', '失敗階段: 請求韌體'],
  ['en', 'Download incomplete', 'Download request denied', 'Failed stage: Request firmware'],
]) {
  const localized = await readyPage(async () => response(403), { locale });
  await localized.install();
  assert.equal(localized.el('status').textContent, status);
  assert.equal(localized.el('failure-title').textContent, title);
  assert.equal(localized.el('failure-code').textContent, 'DOWNLOAD_HTTP_403');
  assert.ok(report(localized).includes(failedStage));
}

for (const [status, message] of [[403, '被拒绝'], [429, '过于频繁'], [404, '未找到'], [503, '服务暂不可用'], [418, '下载未成功']]) {
  const p = await readyPage(async () => response(status));
  await p.install();
  assert.equal(p.erases, 0);
  assert.equal(p.writes, 0);
  assert.match(p.el('failure-title').textContent, new RegExp(message));
  assert.match(p.el('failure-message').textContent, /尚未擦除或写入/);
  assert.equal(p.el('failure-code').textContent, `DOWNLOAD_HTTP_${status}`);
  assert.equal(p.el('status').textContent, '下载未完成');
  assert.equal(p.el('connection-help').hidden, true);
  assert.match(report(p), new RegExp(`DOWNLOAD_HTTP_${status}`));
  assert.match(report(p), /test-request-123/);
  assert.match(report(p), /固件版本: 0.3.0/);
  assert.doesNotMatch(report(p), /https?:|example\.com|firmware\.bin|下载地址|secret|token=|private|fragment|user@/);
  await p.copy();
  assert.equal(p.copied, report(p));
  assert.match(p.el('copy-status').textContent, /已复制/);
}

const unreachable = await readyPage(async () => { throw new TypeError('Failed to fetch'); }, { copyFailure: true });
await unreachable.install();
assert.equal(unreachable.erases, 0);
assert.equal(unreachable.writes, 0);
assert.match(report(unreachable), /DOWNLOAD_UNREACHABLE/);
assert.match(report(unreachable), /未取得响应/);
assert.doesNotMatch(unreachable.el('failure-title').textContent, /被拒绝|防盗刷/);
await unreachable.copy();
assert.equal(unreachable.el('diagnostic-details').open, true);
assert.equal(unreachable.el('diagnostic-text').selected, true);

const interrupted = await readyPage(async () => ({ ok: true, status: 200, headers: new Headers(),
  async arrayBuffer() { throw new TypeError('Connection reset'); } }));
await interrupted.install();
assert.equal(interrupted.erases, 0);
assert.equal(interrupted.writes, 0);
assert.match(report(interrupted), /DOWNLOAD_INTERRUPTED/);
assert.match(report(interrupted), /HTTP 状态: 200/);

const mismatch = await readyPage(async () => response(200), { checksum: '0'.repeat(64) });
await mismatch.install();
assert.equal(mismatch.erases, 0);
assert.equal(mismatch.writes, 0);
assert.match(report(mismatch), /VERIFY_MISMATCH/);
assert.match(report(mismatch), new RegExp(sha256));

const brokenWrite = await readyPage(async () => response(200), { writeFailure: true });
await brokenWrite.install();
assert.equal(brokenWrite.writes, 1);
assert.match(report(brokenWrite), /FLASH_FAILED/);
assert.match(report(brokenWrite), /已进入擦写流程: 是/);
assert.doesNotMatch(brokenWrite.el('failure-message').textContent, /尚未擦除/);
assert.equal(brokenWrite.el('connection-help').hidden, false);

const brokenErase = await readyPage(async () => response(200), { eraseFailure: true });
await brokenErase.install();
assert.equal(brokenErase.erases, 1);
assert.equal(brokenErase.writes, 0);
assert.match(report(brokenErase), /失败阶段: 擦除整片闪存/);
assert.match(report(brokenErase), /已进入擦写流程: 是/);
assert.equal(brokenErase.el('bar').parentElement.dataset.indeterminate, 'false');

const eraseStarted = Promise.withResolvers(), finishErase = Promise.withResolvers();
const writeStarted = Promise.withResolvers(), finishWrite = Promise.withResolvers();
const resetStarted = Promise.withResolvers(), finishReset = Promise.withResolvers();
const flashing = await readyPage(async () => response(200), {
  async onErase() { eraseStarted.resolve(); await finishErase.promise; },
  async onWrite(options) {
    assert.equal(options.eraseAll, false);
    assert.equal(flashing.el('stage').textContent, '正在准备写入');
    options.reportProgress(0, 0, 100);
    assert.equal(flashing.el('bar').parentElement.attributes['aria-valuenow'], '0');
    options.reportProgress(0, 42, 100);
    assert.equal(flashing.el('percent').textContent, '42%');
    assert.equal(flashing.el('bar').style.width, '42%');
    assert.equal(flashing.el('bar').parentElement.dataset.indeterminate, 'false');
    options.reportProgress(0, 100, 100);
    writeStarted.resolve();
    await finishWrite.promise;
  },
  async onRelease() { resetStarted.resolve(); await finishReset.promise; },
});
function assertWaiting(stage) {
  assert.equal(flashing.card.dataset.phase, 'writing');
  assert.equal(flashing.el('stage').textContent, stage);
  assert.equal(flashing.el('percent').hidden, true);
  assert.equal(flashing.el('bar').parentElement.dataset.indeterminate, 'true');
  assert.equal(flashing.el('bar').parentElement.attributes['aria-valuenow'], undefined);
}
const installation = flashing.install();
assertWaiting('正在下载固件');
await eraseStarted.promise;
assertWaiting('正在擦除整片闪存');
assert.equal(flashing.writes, 0);
finishErase.resolve();
await writeStarted.promise;
assertWaiting('正在完成写入并校验');
finishWrite.resolve();
await resetStarted.promise;
assertWaiting('正在发送重启指令');
finishReset.resolve();
await installation;
assert.equal(flashing.erases, 1);
assert.equal(flashing.card.dataset.phase, 'done');
assert.equal(flashing.el('bar').parentElement.dataset.indeterminate, 'false');

const failedVerification = await readyPage(async () => response(200), { async onWrite(options) {
  options.reportProgress(0, 100, 100);
  throw new Error('Device checksum mismatch');
} });
await failedVerification.install();
assert.equal(failedVerification.card.dataset.phase, 'failed');
assert.match(report(failedVerification), /失败阶段: 完成写入并校验/);
assert.equal(failedVerification.el('bar').parentElement.dataset.indeterminate, 'false');

const cancelled = await readyPage(async () => response(403), { async onChoose(attempt) {
  if (attempt > 1) throw new Error('Chooser cancelled');
} });
await cancelled.install();
const previousReport = report(cancelled);
await cancelled.reconnect();
assert.equal(cancelled.card.dataset.phase, 'failed');
assert.equal(report(cancelled), previousReport);
assert.equal(cancelled.writes, 0);

const brokenConnection = page(async () => response(200), { connectionFailure: true });
await brokenConnection.connect();
assert.equal(brokenConnection.el('failure-code').textContent, 'CONNECT_FAILED');
assert.equal(brokenConnection.el('connection-help').hidden, false);
assert.equal(brokenConnection.writes, 0);

const unsafeHeader = await readyPage(async () => new Response('', { status: 403,
  headers: { 'x-request-id': 'https://example.com/firmware.bin?token=private' } }));
await unsafeHeader.install();
assert.doesNotMatch(report(unsafeHeader), /example\.com|token=|x-request-id/);

let attempt = 0;
const retry = await readyPage(async () => response(++attempt === 1 ? 403 : 200));
await retry.install();
assert.equal(retry.el('diagnostics').hidden, false);
await retry.reconnect();
assert.equal(retry.card.dataset.phase, 'connected');
assert.equal(retry.writes, 0);
assert.equal(attempt, 1);
assert.equal(retry.el('confirm').checked, false);
assert.equal(retry.el('install').disabled, true);
retry.el('confirm').checked = true;
retry.el('confirm').handlers.change();
assert.equal(retry.el('install').disabled, false);
await retry.install();
assert.equal(retry.card.dataset.phase, 'done');
assert.equal(retry.el('diagnostics').hidden, true);
assert.equal(report(retry), '');

test('the device chooser accepts only one connection request at a time', async () => {
  const chooser = Promise.withResolvers();
  const installer = page(async () => response(200), { onChoose: () => chooser.promise });
  const pending = installer.connect();
  const duplicate = installer.connect();
  chooser.resolve();
  await Promise.all([pending, duplicate]);
  assert.equal(installer.choosers, 1);
  assert.equal(installer.card.dataset.phase, 'connected');
});

test('closing the connection blocks install, a second disconnect and reconnect', async () => {
  const closing = Promise.withResolvers(), closed = Promise.withResolvers();
  let downloads = 0;
  const installer = await readyPage(async () => { downloads++; return response(200); }, {
    async onRelease() { closing.resolve(); await closed.promise; },
  });
  const pending = installer.disconnect();
  await closing.promise;
  const closingStatus = installer.el('status').textContent;
  const install = installer.install();
  const duplicate = installer.disconnect();
  const connect = installer.connect();
  closed.resolve();
  await Promise.all([pending, install, duplicate, connect]);
  assert.equal(downloads, 0);
  assert.equal(installer.releases, 1);
  assert.equal(installer.choosers, 1);
  assert.equal(closingStatus, installMessages['zh-Hans'].client.releasing);
  assert.equal(installer.card.dataset.phase, 'idle');
});

for (const operation of ['disconnect', 'install', 'failed install']) {
  test(`a failed watchdog restart remains visible after ${operation} and serial close`, async () => {
    const installer = await readyPage(async () => response(operation === 'failed install' ? 503 : 200), {
      async onRestart() { throw new Error('Device did not accept the restart command'); },
    });
    await (operation === 'disconnect' ? installer.disconnect() : installer.install());
    assert.equal(installer.releases, 1);
    assert.match(installer.el('error').textContent, /强制关机/);
    if (operation === 'failed install') assert.equal(installer.el('failure-code').textContent, 'DOWNLOAD_HTTP_503');
  });
}

test('a close error on a still-connected port leaves a recovery notice', async () => {
  const installer = await readyPage(async () => response(200), {
    async onRelease() { throw new Error('Cannot close the open serial port'); },
  });
  await installer.install();
  assert.equal(installer.card.dataset.phase, 'done');
  assert.match(installer.el('error').textContent, /强制关机/);
});

test('serial disappearance after an accepted watchdog restart needs no recovery notice', async () => {
  const installer = await readyPage(async () => response(200), {
    async onRelease(port) {
      port.connected = false;
      throw new Error('The port disappeared during the restart');
    },
  });
  await installer.install();
  assert.equal(installer.card.dataset.phase, 'done');
  assert.equal(installer.el('error').hidden, true);
});
