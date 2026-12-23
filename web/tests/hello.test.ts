import test from 'node:test';
import assert from 'node:assert/strict';
import { activeModeOf, buildHelloMessage, HELLO_TOPICS } from '../src/api/hello.ts';

test('hello envoie le mode actif et les sujets', () => {
  const hello = buildHelloMessage(HELLO_TOPICS, null, 'nuit');
  assert.equal(hello.type, 'hello');
  assert.deepEqual(hello.topics, [...HELLO_TOPICS]);
  assert.equal(hello.mode, 'nuit');
  assert.equal('since' in hello, false);
});

test('hello omet le mode absent ou vide', () => {
  assert.equal('mode' in buildHelloMessage(HELLO_TOPICS, 42, null), false);
  assert.equal('mode' in buildHelloMessage(HELLO_TOPICS, 42, '   '), false);
  const hello = buildHelloMessage(HELLO_TOPICS, 42, '');
  assert.equal(hello.since, 42);
});

test('hello garde since et nettoie le mode', () => {
  const hello = buildHelloMessage(HELLO_TOPICS, 1400, '  nuit  ');
  assert.equal(hello.since, 1400);
  assert.equal(hello.mode, 'nuit');
});

test('activeModeOf lit le mode actif du magasin', () => {
  assert.equal(activeModeOf({ data: { mode: { mode: 'nuit' } } }), 'nuit');
  assert.equal(activeModeOf({ data: { mode: { mode: '  maison ' } } }), 'maison');
  assert.equal(activeModeOf({ data: { mode: null } }), null);
  assert.equal(activeModeOf({ data: { mode: { mode: '  ' } } }), null);
  assert.equal(activeModeOf(null), null);
});
