import test, { after, before } from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'vite';

let vite;
let http;

before(async () => {
  vite = await createServer({
    configFile: false,
    root: process.cwd(),
    server: { middlewareMode: true },
    appType: 'custom',
    logLevel: 'silent',
  });
  http = await vite.ssrLoadModule('/src/api/http.ts');
});

after(async () => {
  await vite?.close();
});

test('requêtes de commande : chemins, en-têtes, corps et ACK', async () => {
  const originalFetch = globalThis.fetch;
  const originalWindow = globalThis.window;
  const requests = [];
  globalThis.window = { setTimeout, clearTimeout };
  globalThis.fetch = async (url, init) => {
    requests.push({ url, init });
    return new Response(JSON.stringify({ commandId: `cmd_${requests.length}`, status: 'pending' }), {
      status: 202,
      headers: { 'Content-Type': 'application/json' },
    });
  };
  try {
    await http.createCommandRequest(
      'tok',
      { deviceId: 'salon-lampe-01', action: 'setLevel', params: { level: 40 } },
      { idempotencyKey: 'key-1', confirm: true },
    );
    await http.runSceneRequest('tok', 'scene/soir', {
      params: { fast: true },
      idempotencyKey: 'key-2',
    });
    await http.runGroupRequest('tok', 'groupe-1', { confirm: true });
    await http.runMacroRequest('tok', 'macro-1', { params: {} });

    assert.equal(requests.length, 4);
    assert.equal(requests[0].url, '/api/v1/commands');
    assert.equal(requests[0].init.method, 'POST');
    assert.equal(requests[0].init.headers.Authorization, 'Bearer tok');
    assert.equal(requests[0].init.headers['Idempotency-Key'], 'key-1');
    assert.equal(requests[0].init.headers['X-Confirm'], 'true');
    assert.deepEqual(JSON.parse(requests[0].init.body), {
      deviceId: 'salon-lampe-01',
      action: 'setLevel',
      params: { level: 40 },
    });

    assert.equal(requests[1].url, '/api/v1/scenes/scene%2Fsoir/run');
    assert.equal(requests[1].init.headers['Idempotency-Key'], 'key-2');
    assert.equal(requests[1].init.headers['X-Confirm'], undefined);
    assert.deepEqual(JSON.parse(requests[1].init.body), { params: { fast: true } });

    assert.equal(requests[2].url, '/api/v1/groups/groupe-1/run');
    assert.equal(requests[2].init.headers['X-Confirm'], 'true');
    assert.equal(requests[2].init.headers['Idempotency-Key'], undefined);
    assert.equal(requests[2].init.body, undefined);

    assert.equal(requests[3].url, '/api/v1/macros/macro-1/run');
    assert.equal(requests[3].init.headers['Idempotency-Key'], undefined);
    assert.deepEqual(JSON.parse(requests[3].init.body), { params: {} });
  } finally {
    globalThis.fetch = originalFetch;
    if (originalWindow === undefined) delete globalThis.window;
    else globalThis.window = originalWindow;
  }
});

test('ACK invalide ou réponse d’erreur : rejet contrôlé', async () => {
  const originalFetch = globalThis.fetch;
  const originalWindow = globalThis.window;
  globalThis.window = { setTimeout, clearTimeout };
  try {
    globalThis.fetch = async () =>
      new Response(JSON.stringify({ status: 'pending' }), {
        status: 202,
        headers: { 'Content-Type': 'application/json' },
      });
    await assert.rejects(
      () => http.createCommandRequest('tok', { deviceId: 'd', action: 'on' }),
      (error) => error.code === 'invalid_response',
    );

    globalThis.fetch = async () =>
      new Response(
        JSON.stringify({
          error: { code: 'confirmation_required', message: 'Confirmation obligatoire' },
          requestId: 'req-1',
        }),
        { status: 422, headers: { 'Content-Type': 'application/json' } },
      );
    await assert.rejects(
      () => http.runSceneRequest('tok', 'scene-1'),
      (error) =>
        error.status === 422 &&
        error.code === 'confirmation_required' &&
        error.message === 'Confirmation obligatoire',
    );
  } finally {
    globalThis.fetch = originalFetch;
    if (originalWindow === undefined) delete globalThis.window;
    else globalThis.window = originalWindow;
  }
});

test('écran cible : requête GET /ui/layout?layoutId et validation', async () => {
  const originalFetch = globalThis.fetch;
  const originalWindow = globalThis.window;
  const requests = [];
  globalThis.window = { setTimeout, clearTimeout };
  globalThis.fetch = async (url, init) => {
    requests.push({ url, init });
    if (requests.length === 1) {
      return new Response(
        JSON.stringify({
          layoutId: 'salon-detail',
          name: 'Détail salon',
          revision: 2,
          widgets: [{ id: 'w1', type: 'button_action', label: 'Lampe' }],
        }),
        { status: 200, headers: { 'Content-Type': 'application/json' } },
      );
    }
    return new Response(JSON.stringify({ widgets: 'invalide' }), {
      status: 200,
      headers: { 'Content-Type': 'application/json' },
    });
  };
  try {
    const layout = await http.getLayoutRequest('tok', 'salon/detail');
    assert.equal(requests[0].url, '/api/v1/ui/layout?layoutId=salon%2Fdetail');
    assert.equal(requests[0].init.method, 'GET');
    assert.equal(requests[0].init.headers.Authorization, 'Bearer tok');
    assert.equal(layout.layoutId, 'salon-detail');
    assert.equal(layout.name, 'Détail salon');
    assert.equal(layout.widgets.length, 1);

    await assert.rejects(
      () => http.getLayoutRequest('tok', 'x'),
      (error) => error.code === 'invalid_response',
    );
  } finally {
    globalThis.fetch = originalFetch;
    if (originalWindow === undefined) delete globalThis.window;
    else globalThis.window = originalWindow;
  }
});
