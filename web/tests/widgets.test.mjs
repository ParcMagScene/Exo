import test, { after, before } from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'vite';

class FakeElement {
  constructor(tag) {
    this.tagName = tag.toUpperCase();
    this.attributes = new Map();
    this.children = [];
    this.listeners = new Map();
    this.disabled = false;
    this.checked = false;
    this.value = '';
    this.type = '';
    this.hidden = false;
    this.focused = false;
    this.style = {
      props: {},
      setProperty(name, value) {
        this.props[name] = value;
      },
      getPropertyValue(name) {
        return this.props[name] ?? '';
      },
    };
  }

  setAttribute(name, value) {
    this.attributes.set(name, value);
    if (name === 'type') this.type = value;
    if (name === 'value') this.value = value;
  }

  getAttribute(name) {
    return this.attributes.get(name) ?? null;
  }

  append(...nodes) {
    for (const node of nodes) {
      if (node === undefined || node === null || node === false) continue;
      this.children.push(node);
    }
  }

  replaceChildren(...nodes) {
    this.children = [];
    this.append(...nodes);
  }

  get textContent() {
    return this.children
      .map((child) => (typeof child === 'string' ? child : child.textContent))
      .join('');
  }

  set textContent(value) {
    this.children = value === '' ? [] : [String(value)];
  }

  addEventListener(type, listener) {
    const list = this.listeners.get(type) ?? [];
    list.push(listener);
    this.listeners.set(type, list);
  }

  dispatch(type, extra = {}) {
    const event = {
      type,
      target: this,
      currentTarget: this,
      preventDefault() {},
      ...extra,
    };
    for (const listener of this.listeners.get(type) ?? []) listener(event);
  }

  focus() {
    this.focused = true;
  }
}

class FakeDocument {
  createElement(tag) {
    return new FakeElement(tag);
  }
}

function classes(node) {
  return (node.getAttribute('class') ?? '').split(/\s+/).filter(Boolean);
}

function all(root, predicate) {
  const found = [];
  const walk = (node) => {
    if (!(node instanceof FakeElement)) return;
    if (predicate(node)) found.push(node);
    for (const child of node.children) walk(child);
  };
  walk(root);
  return found;
}

function byClass(root, name) {
  return all(root, (node) => classes(node).includes(name));
}

function makeState({ devices = {}, scenes = {} } = {}) {
  return { data: { devices, scenes, commands: {} } };
}

function makeContext(options = {}) {
  const state = options.state ?? makeState();
  const calls = [];
  const waits = [];
  const listeners = new Set();
  let counter = 0;
  const ctx = {
    role: options.role ?? 'pilotage',
    getState: () => state,
    subscribe: (listener) => {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    execute: async (command) => {
      calls.push(command);
      if (options.execute) return options.execute(command, calls.length);
      counter += 1;
      return { commandId: `cmd_${counter}` };
    },
    waitForCommand: async (commandId) => {
      waits.push(commandId);
      if (options.waitOutcome) return options.waitOutcome(commandId);
      return { status: 'done' };
    },
  };
  return {
    ctx,
    state,
    calls,
    waits,
    emit: () => {
      for (const listener of listeners) listener();
    },
  };
}

async function settle() {
  await new Promise((resolve) => setTimeout(resolve, 0));
}

let vite;
let renderer;
let common;

before(async () => {
  globalThis.document = new FakeDocument();
  vite = await createServer({
    configFile: false,
    root: process.cwd(),
    server: { middlewareMode: true },
    appType: 'custom',
    logLevel: 'silent',
  });
  renderer = await vite.ssrLoadModule('/src/widgets/renderer.ts');
  common = await vite.ssrLoadModule('/src/widgets/common.ts');
});

after(async () => {
  await vite?.close();
  delete globalThis.document;
});

test('le renderer affiche les widgets connus et ignore un widget inconnu avec un message', () => {
  const state = makeState({
    devices: {
      'salon-lampe-01': { deviceId: 'salon-lampe-01', state: { on: true, level: 40, mode: 'confort' } },
    },
    scenes: { 'scene-soir': { sceneId: 'scene-soir', requiresConfirmation: false } },
  });
  const { ctx } = makeContext({ state });
  const handle = renderer.renderLayoutWidgets(
    {
      widgets: [
        { id: 'w1', type: 'button_action', label: 'Lampe', target: { kind: 'device', id: 'salon-lampe-01' } },
        { id: 'w2', type: 'switch', deviceId: 'salon-lampe-01', label: 'Lampe' },
        {
          id: 'w3',
          type: 'slider',
          deviceId: 'salon-lampe-01',
          label: 'Niveau',
          action: 'setLevel',
          minimum: 0,
          maximum: 100,
          step: 5,
        },
        {
          id: 'w4',
          type: 'select',
          deviceId: 'salon-lampe-01',
          label: 'Mode',
          action: 'setMode',
          options: [{ value: 'confort', label: 'Confort' }],
        },
        { id: 'w5', type: 'scene_button', sceneId: 'scene-soir', label: 'Soirée' },
        {
          id: 'w6',
          type: 'tile_group',
          title: 'Rapide',
          columns: 2,
          items: [{ id: 't1', type: 'button_action', label: 'Une', target: { kind: 'device', id: 'salon-lampe-01' } }],
        },
        { id: 'w7', type: 'hologramme', label: 'Inconnu' },
      ],
    },
    ctx,
  );
  const root = handle.element;
  for (const name of [
    'widget-button-action',
    'widget-switch',
    'widget-slider',
    'widget-select',
    'widget-button-scene',
    'widget-tile-group',
  ]) {
    assert.ok(byClass(root, name).length >= 1, `classe absente : ${name}`);
  }
  const unknown = byClass(root, 'widget-unknown');
  assert.equal(unknown.length, 1);
  assert.match(unknown[0].textContent, /hologramme/);
  assert.match(unknown[0].textContent, /ignoré/);
  assert.deepEqual(
    [...renderer.SUPPORTED_WIDGET_TYPES].sort(),
    ['button_action', 'scene_button', 'select', 'slider', 'switch', 'tile_group'],
  );
});

test('bouton-action envoie la commande appareil et attend l’événement', async () => {
  const { ctx, calls, waits } = makeContext();
  const handle = renderer.renderWidget(
    {
      id: 'b1',
      type: 'button_action',
      label: 'Lampe',
      target: { kind: 'device', id: 'salon-lampe-01' },
    },
    ctx,
  );
  const button = byClass(handle.element, 'widget-button')[0];
  button.dispatch('click');
  await settle();
  assert.deepEqual(calls, [
    {
      kind: 'device',
      deviceId: 'salon-lampe-01',
      action: 'toggle',
      params: undefined,
      confirm: false,
    },
  ]);
  assert.deepEqual(waits, ['cmd_1']);
  assert.equal(byClass(handle.element, 'widget-status')[0].textContent, 'Commande terminée.');
  assert.equal(button.disabled, false);
});

test('les cibles bouton scène, groupe et macro sont converties correctement', () => {
  assert.deepEqual(common.commandForButtonWidget({ target: { kind: 'scene', id: 'soir' } }), {
    kind: 'scene',
    sceneId: 'soir',
    params: undefined,
    confirm: false,
  });
  assert.deepEqual(common.commandForButtonWidget({ target: { kind: 'group', id: 'salon' } }), {
    kind: 'group',
    groupId: 'salon',
    params: undefined,
    confirm: false,
  });
  assert.deepEqual(common.commandForButtonWidget({ target: { kind: 'macro', id: 'nuit' } }), {
    kind: 'macro',
    macroId: 'nuit',
    params: undefined,
    confirm: false,
  });
  assert.equal(common.commandForButtonWidget({ target: { kind: 'action', id: 'x' } }), null);
});

test('interrupteur envoie on ou off puis attend l’événement', async () => {
  const device = { deviceId: 'prise-01', state: { on: false } };
  const state = makeState({ devices: { 'prise-01': device } });
  const { ctx, calls, waits, emit } = makeContext({ state });
  const handle = renderer.renderWidget(
    { id: 's1', type: 'switch', deviceId: 'prise-01', label: 'Prise' },
    ctx,
  );
  const input = byClass(handle.element, 'widget-switch-input')[0];
  assert.equal(input.checked, false);
  input.checked = true;
  input.dispatch('change');
  await settle();
  assert.deepEqual(calls, [{ kind: 'device', deviceId: 'prise-01', action: 'on' }]);
  assert.deepEqual(waits, ['cmd_1']);
  device.state.on = true;
  emit();
  assert.equal(input.checked, true);
});

test('curseur : aucun envoi pendant input, un seul envoi au relâchement (UI-16)', async () => {
  const state = makeState({
    devices: { 'volet-01': { deviceId: 'volet-01', state: { position: 20 } } },
  });
  const { ctx, calls, waits } = makeContext({ state });
  const handle = renderer.renderWidget(
    {
      id: 'sl1',
      type: 'slider',
      deviceId: 'volet-01',
      label: 'Volet',
      action: 'setPosition',
      minimum: 0,
      maximum: 100,
      step: 5,
    },
    ctx,
  );
  const input = byClass(handle.element, 'widget-slider-input')[0];
  const output = byClass(handle.element, 'widget-slider-value')[0];
  assert.equal(input.value, '20');

  for (const value of ['35', '50', '75']) {
    input.value = value;
    input.dispatch('input');
    assert.equal(output.textContent, value);
  }
  assert.equal(calls.length, 0);

  input.value = '80';
  input.dispatch('input');
  input.dispatch('change');
  await settle();
  assert.deepEqual(calls, [
    {
      kind: 'device',
      deviceId: 'volet-01',
      action: 'setPosition',
      params: { position: 80 },
    },
  ]);
  assert.deepEqual(waits, ['cmd_1']);
  assert.equal(output.textContent, '80');
});

test('sélecteur envoie l’action et le paramètre du mode choisi', async () => {
  const state = makeState({
    devices: { 'thermo-01': { deviceId: 'thermo-01', state: { mode: 'confort' } } },
  });
  const { ctx, calls, waits } = makeContext({ state });
  const handle = renderer.renderWidget(
    {
      id: 'se1',
      type: 'select',
      deviceId: 'thermo-01',
      label: 'Mode',
      action: 'setMode',
      options: [
        { value: 'confort', label: 'Confort' },
        { value: 'eco', label: 'Éco' },
      ],
    },
    ctx,
  );
  const select = byClass(handle.element, 'widget-select-input')[0];
  assert.equal(select.value, 'confort');
  select.value = 'eco';
  select.dispatch('change');
  await settle();
  assert.deepEqual(calls, [
    {
      kind: 'device',
      deviceId: 'thermo-01',
      action: 'setMode',
      params: { mode: 'eco' },
    },
  ]);
  assert.deepEqual(waits, ['cmd_1']);
});

test('bouton-scène lance la scène et attend l’événement', async () => {
  const state = makeState({
    scenes: { 'scene-soir': { sceneId: 'scene-soir', requiresConfirmation: false } },
  });
  const { ctx, calls, waits } = makeContext({ state });
  const handle = renderer.renderWidget(
    { id: 'sc1', type: 'scene_button', sceneId: 'scene-soir', label: 'Soirée' },
    ctx,
  );
  const button = byClass(handle.element, 'widget-button')[0];
  button.dispatch('click');
  await settle();
  assert.deepEqual(calls, [{ kind: 'scene', sceneId: 'scene-soir' }]);
  assert.deepEqual(waits, ['cmd_1']);
});

test('action à risque : confirmation en deux temps obligatoire avant envoi', async () => {
  const { ctx, calls, waits } = makeContext();
  const handle = renderer.renderWidget(
    {
      id: 'risk',
      type: 'button_action',
      label: 'Ouvrir portail',
      requiresConfirmation: true,
      target: { kind: 'device', id: 'portail-01', action: 'open' },
    },
    ctx,
  );
  const mainButton = byClass(handle.element, 'widget-button')[0];
  const confirmBox = byClass(handle.element, 'widget-confirm')[0];
  assert.equal(confirmBox.hidden, true);
  mainButton.dispatch('click');
  assert.equal(calls.length, 0);
  assert.equal(confirmBox.hidden, false);
  assert.equal(mainButton.disabled, true);

  const buttons = all(confirmBox, (node) => node.tagName === 'BUTTON');
  const confirmButton = buttons.find((node) => node.textContent === 'Confirmer');
  confirmButton.dispatch('click');
  await settle();
  assert.deepEqual(calls, [
    {
      kind: 'device',
      deviceId: 'portail-01',
      action: 'open',
      params: undefined,
      confirm: true,
    },
  ]);
  assert.deepEqual(waits, ['cmd_1']);
});

test('groupe de tuiles : commande par tuile et échec partiel visible (UI-15)', async () => {
  const state = makeState({
    devices: {
      a: { deviceId: 'a', state: { on: false } },
      b: { deviceId: 'b', state: { on: false } },
    },
  });
  const outcomes = {
    cmd_1: { status: 'done' },
    cmd_2: { status: 'failed', error: { message: 'Appareil hors ligne' } },
  };
  const { ctx, calls, waits } = makeContext({ state, waitOutcome: (id) => outcomes[id] });
  const handle = renderer.renderWidget(
    {
      id: 'grp',
      type: 'tile_group',
      title: 'Actions',
      columns: 3,
      items: [
        { id: 't1', type: 'button_action', label: 'A', target: { kind: 'device', id: 'a', action: 'on' } },
        { id: 't2', type: 'button_action', label: 'B', target: { kind: 'device', id: 'b', action: 'on' } },
      ],
    },
    ctx,
  );
  const grid = byClass(handle.element, 'tile-group-grid')[0];
  assert.equal(grid.style.getPropertyValue('--tile-columns'), '3');
  const buttons = byClass(grid, 'widget-button');
  assert.equal(buttons.length, 2);
  buttons[0].dispatch('click');
  buttons[1].dispatch('click');
  await settle();
  assert.equal(calls.length, 2);
  assert.deepEqual(waits, ['cmd_1', 'cmd_2']);
  const statuses = byClass(grid, 'widget-status').map((node) => node.textContent);
  assert.deepEqual(statuses, ['Commande terminée.', 'Échec : Appareil hors ligne']);
});

test('rôle lecture : actions désactivées et aucune commande', async () => {
  const state = makeState({
    devices: { 'lampe-01': { deviceId: 'lampe-01', state: { on: false } } },
  });
  const { ctx, calls } = makeContext({ role: 'lecture', state });
  const buttonHandle = renderer.renderWidget(
    { id: 'b1', type: 'button_action', label: 'Lampe', target: { kind: 'device', id: 'lampe-01' } },
    ctx,
  );
  const switchHandle = renderer.renderWidget(
    { id: 's1', type: 'switch', deviceId: 'lampe-01', label: 'Lampe' },
    ctx,
  );
  const sliderHandle = renderer.renderWidget(
    { id: 'sl1', type: 'slider', deviceId: 'lampe-01', label: 'Niveau' },
    ctx,
  );
  const selectHandle = renderer.renderWidget(
    {
      id: 'se1',
      type: 'select',
      deviceId: 'lampe-01',
      label: 'Mode',
      action: 'setMode',
      options: [{ value: 'confort', label: 'Confort' }],
    },
    ctx,
  );
  const button = byClass(buttonHandle.element, 'widget-button')[0];
  const switchInput = byClass(switchHandle.element, 'widget-switch-input')[0];
  const sliderInput = byClass(sliderHandle.element, 'widget-slider-input')[0];
  const selectInput = byClass(selectHandle.element, 'widget-select-input')[0];
  assert.equal(button.disabled, true);
  assert.equal(switchInput.disabled, true);
  assert.equal(sliderInput.disabled, true);
  assert.equal(selectInput.disabled, true);
  button.dispatch('click');
  await settle();
  assert.equal(calls.length, 0);
});
