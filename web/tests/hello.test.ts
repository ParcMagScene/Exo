import test from 'node:test';
import assert from 'node:assert/strict';
import { buildHelloMessage, HELLO_TOPICS } from '../src/api/hello.ts';

test('hello envoie le mode actif et les sujets', () => {
  const hello = buildHelloMessage(HELLO_TOPICS, null, 'nuit');
  assert.equal(hello.type, 'hello');
  assert.deepEqual(hello.topics, [...HELLO_TOPICS]);
  assert.equal(hello.mode, 'nuit');
  assert.equal('since' in hello, false);
});

test('hello omet le mode absent, vide ou trop long', () => {
  for (const mode of [undefined, null, '', '   ', 'x'.repeat(33)]) {
    const hello = buildHelloMessage(HELLO_TOPICS, 42, mode);
    assert.equal('mode' in hello, false);
    assert.equal(hello.since, 42);
  }
  assert.equal(buildHelloMessage(HELLO_TOPICS, null, 'x'.repeat(32)).mode, 'x'.repeat(32));
});

test('hello garde since et nettoie le mode', () => {
  const hello = buildHelloMessage(HELLO_TOPICS, 1400, '  nuit  ');
  assert.equal(hello.since, 1400);
  assert.equal(hello.mode, 'nuit');
});

test('hello écoute le plan de l’étage par défaut', () => {
  assert.ok(HELLO_TOPICS.includes('floorplan:0'));
});
