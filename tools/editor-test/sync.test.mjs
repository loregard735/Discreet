import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const html = readFileSync(new URL('../../profile-editor/index.html', import.meta.url), 'utf8');
const m = html.match(/\/\/ sync:begin\n([\s\S]*?)\/\/ sync:end/);
if (!m) throw new Error('no "// sync:begin" ... "// sync:end" block in profile-editor/index.html');
const { newId, planPull, planPush } = vm.runInNewContext(
  `'use strict';\n${m[1]}\n;({ newId, planPull, planPush })`, { crypto: globalThis.crypto });

const local = (id, o = {}) => ({ id, name: id, updated: 100, dirty: false, phases: [], ...o });
const remote = (id, updated = 100, name = id) => ({ id, name, updated });
const plain = (x) => JSON.parse(JSON.stringify(x));

test('newId is 8 lowercase hex characters', () => {
  const ids = new Set(Array.from({ length: 50 }, newId));
  for (const id of ids) assert.match(id, /^[0-9a-f]{8}$/);
  assert.ok(ids.size > 45);
});

test('pull adds remote-only profiles', () => {
  const r = planPull([local('aaaaaaaa')], [remote('aaaaaaaa'), remote('bbbbbbbb')], []);
  assert.deepEqual(plain(r.add), ['bbbbbbbb']);
  assert.deepEqual(plain(r.update), []);
});

test('pull skips locally deleted ids', () => {
  const r = planPull([], [remote('aaaaaaaa'), remote('bbbbbbbb')], ['aaaaaaaa']);
  assert.deepEqual(plain(r.add), ['bbbbbbbb']);
});

test('pull updates clean profiles that are newer remotely', () => {
  const r = planPull([local('aaaaaaaa', { updated: 100 }), local('bbbbbbbb', { updated: 300 })],
    [remote('aaaaaaaa', 200), remote('bbbbbbbb', 200)], []);
  assert.deepEqual(plain(r.update), ['aaaaaaaa']);
  assert.deepEqual(plain(r.add), []);
});

test('pull leaves dirty profiles alone', () => {
  const r = planPull([local('aaaaaaaa', { updated: 100, dirty: true })], [remote('aaaaaaaa', 900)], []);
  assert.deepEqual(plain(r.update), []);
  assert.deepEqual(plain(r.add), []);
});

test('pull gives a profile from before ids the machine id of the same name', () => {
  const r = planPull([local('11111111', { name: 'Shot 1', dirty: true, legacy: true }), local('22222222', { name: 'Novo' })],
    [remote('aaaaaaaa', 0, 'Shot 1'), remote('bbbbbbbb', 0, 'Novo')], []);
  assert.deepEqual(plain(r.adopt), [{ id: '11111111', remote: 'aaaaaaaa' }]);
  assert.deepEqual(plain(r.add), ['bbbbbbbb']);
});

test('a profile from before ids without unsent edits takes the machine copy', () => {
  const r = planPull([local('11111111', { name: 'Shot 1', dirty: false, updated: 0, legacy: true })],
    [remote('aaaaaaaa', 0, 'Shot 1')], []);
  assert.deepEqual(plain(r.adopt), [{ id: '11111111', remote: 'aaaaaaaa' }]);
  assert.deepEqual(plain(r.update), ['aaaaaaaa']);
  assert.deepEqual(plain(planPush([local('aaaaaaaa', { dirty: false })], [])), { remove: [], save: [] });
});

test('push removes deleted then saves dirty', () => {
  const r = planPush([local('aaaaaaaa'), local('bbbbbbbb', { dirty: true })], ['cccccccc']);
  assert.deepEqual(plain(r), { remove: ['cccccccc'], save: ['bbbbbbbb'] });
});

test('a deleted id and a new profile with the same name are both sent', () => {
  const profiles = [local('bbbbbbbb', { name: 'Shot 1', dirty: true, updated: 500 })];
  const deleted = ['aaaaaaaa'];
  assert.deepEqual(plain(planPush(profiles, deleted)), { remove: ['aaaaaaaa'], save: ['bbbbbbbb'] });
  const r = planPull(profiles, [remote('aaaaaaaa', 100, 'Shot 1')], deleted);
  assert.deepEqual(plain(r), { add: [], update: [], adopt: [] });
});
