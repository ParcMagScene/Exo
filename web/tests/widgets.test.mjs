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

function makeState({
  devices = {},
  scenes = {},
  groups = {},
  macros = {},
  controlsEnabled = true,
} = {}) {
  return {
    data: { devices, scenes, groups, macros, commands: {} },
    connection: { controlsEnabled },
  };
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
    listenerCount: () => listeners.size,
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
  assert.equal(byClass(handle.element, 'widget-confirm').length, 0);
  mainButton.dispatch('click');
  assert.equal(calls.length, 0);
  const confirmBox = byClass(handle.element, 'widget-confirm')[0];
  assert.ok(confirmBox);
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

test('renderer protège les types hérités et les entrées non valides', () => {
  const { ctx } = makeContext();
  for (const type of ['constructor', 'toString', '__proto__']) {
    const handle = renderer.renderWidget({ id: 'x', type }, ctx);
    const unknown = byClass(handle.element, 'widget-unknown');
    assert.equal(unknown.length, 1, `type non ignoré : ${type}`);
    assert.match(unknown[0].textContent, /ignoré/);
  }
  const empty = renderer.renderWidget(null, ctx);
  assert.match(byClass(empty.element, 'widget-unknown')[0].textContent, /sans type/);
});

test('widgets invalides : contrôles désactivés et valeurs bornées', () => {
  const state = makeState({
    devices: {
      volet: { deviceId: 'volet', state: { position: 200 } },
    },
  });
  const { ctx } = makeContext({ state });
  const sw = renderer.renderWidget({ type: 'switch' }, ctx);
  assert.equal(byClass(sw.element, 'widget-switch-input')[0].disabled, true);
  assert.match(byClass(sw.element, 'widget-status')[0].textContent, /invalide/);

  const sl = renderer.renderWidget({ type: 'slider' }, ctx);
  assert.equal(byClass(sl.element, 'widget-slider-input')[0].disabled, true);

  const sel = renderer.renderWidget(
    {
      type: 'select',
      deviceId: 'volet',
      action: 'setMode',
      options: [{ value: '', label: 'Vide' }, null],
    },
    ctx,
  );
  assert.equal(byClass(sel.element, 'widget-select-input')[0].disabled, true);
  assert.match(byClass(sel.element, 'widget-status')[0].textContent, /invalide/);

  const range = renderer.renderWidget(
    {
      id: 'range',
      type: 'slider',
      deviceId: 'volet',
      action: 'setPosition',
      minimum: 0,
      maximum: 100,
      step: 0,
    },
    ctx,
  );
  const input = byClass(range.element, 'widget-slider-input')[0];
  assert.equal(input.getAttribute('step'), '1');
  assert.equal(input.value, '100');
  const lowState = makeState({
    devices: { volet: { deviceId: 'volet', state: { position: -50 } } },
  });
  const lowCtx = makeContext({ state: lowState });
  const low = renderer.renderWidget(
    { id: 'low', type: 'slider', deviceId: 'volet', minimum: 0, maximum: 100 },
    lowCtx.ctx,
  );
  assert.equal(byClass(low.element, 'widget-slider-input')[0].value, '0');

  const group = renderer.renderWidget(
    {
      id: 'tg',
      type: 'tile_group',
      columns: 99,
      items: [
        null,
        { type: 'bogus' },
        { id: 'ok', type: 'button_action', label: 'OK', target: { kind: 'device', id: 'volet' } },
      ],
    },
    ctx,
  );
  const grid = byClass(group.element, 'tile-group-grid')[0];
  assert.equal(grid.style.getPropertyValue('--tile-columns'), '6');
  assert.equal(grid.style.getPropertyValue('--tile-columns-mobile'), '2');
  assert.equal(byClass(grid, 'widget-unknown').length, 2);
  assert.equal(byClass(grid, 'widget-button').length, 1);
});

test('confirmation dynamique : scène à risque, groupe et macro à confirmer', async () => {
  const state = makeState({
    scenes: {},
    groups: { g1: { groupId: 'g1', requiresConfirmation: true } },
    macros: { m1: { macroId: 'm1', requiresConfirmation: true } },
  });
  const { ctx, calls, waits, emit } = makeContext({ state });
  const sceneHandle = renderer.renderWidget(
    { id: 'sc', type: 'scene_button', sceneId: 'risk', label: 'Scène risquée' },
    ctx,
  );
  const sceneButton = byClass(sceneHandle.element, 'widget-button')[0];
  state.data.scenes.risk = { sceneId: 'risk', requiresConfirmation: false, riskLevel: 'high' };
  emit();
  sceneButton.dispatch('click');
  assert.equal(calls.length, 0);
  const sceneConfirm = all(
    byClass(sceneHandle.element, 'widget-confirm')[0],
    (node) => node.tagName === 'BUTTON',
  ).find((node) => node.textContent === 'Confirmer');
  sceneConfirm.dispatch('click');
  await settle();
  assert.deepEqual(calls[0], { kind: 'scene', sceneId: 'risk', confirm: true });

  const groupHandle = renderer.renderWidget(
    {
      id: 'g',
      type: 'button_action',
      label: 'Groupe risqué',
      target: { kind: 'group', id: 'g1' },
    },
    ctx,
  );
  const groupButton = byClass(groupHandle.element, 'widget-button')[0];
  groupButton.dispatch('click');
  assert.equal(calls.length, 1);
  const groupConfirm = all(
    byClass(groupHandle.element, 'widget-confirm')[0],
    (node) => node.tagName === 'BUTTON',
  ).find((node) => node.textContent === 'Confirmer');
  groupConfirm.dispatch('click');
  await settle();
  assert.deepEqual(calls[1], {
    kind: 'group',
    groupId: 'g1',
    params: undefined,
    confirm: true,
  });

  const macroHandle = renderer.renderWidget(
    {
      id: 'm',
      type: 'button_action',
      label: 'Macro risquée',
      target: { kind: 'macro', id: 'm1' },
    },
    ctx,
  );
  const macroButton = byClass(macroHandle.element, 'widget-button')[0];
  macroButton.dispatch('click');
  const macroBox = byClass(macroHandle.element, 'widget-confirm')[0];
  assert.equal(macroBox.hidden, false);
  const cancel = all(macroBox, (node) => node.tagName === 'BUTTON').find(
    (node) => node.textContent === 'Annuler',
  );
  cancel.dispatch('click');
  assert.equal(macroBox.hidden, true);
  assert.equal(macroButton.disabled, false);
  assert.equal(calls.length, 2);
  assert.deepEqual(waits, ['cmd_1', 'cmd_2']);
});

test('hors ligne : contrôles désactivés, puis réactivés au retour en ligne', async () => {
  const state = makeState({
    devices: { d: { deviceId: 'd', state: { on: false, level: 10 } } },
    controlsEnabled: false,
  });
  const { ctx, calls, emit } = makeContext({ state });
  const buttonHandle = renderer.renderWidget(
    { id: 'b', type: 'button_action', label: 'Action', target: { kind: 'device', id: 'd' } },
    ctx,
  );
  const switchHandle = renderer.renderWidget(
    { id: 's', type: 'switch', deviceId: 'd', label: 'Interrupteur' },
    ctx,
  );
  const sliderHandle = renderer.renderWidget(
    { id: 'sl', type: 'slider', deviceId: 'd', label: 'Niveau' },
    ctx,
  );
  const selectHandle = renderer.renderWidget(
    {
      id: 'se',
      type: 'select',
      deviceId: 'd',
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
  assert.match(byClass(buttonHandle.element, 'widget-status')[0].textContent, /Hors ligne/);

  state.connection.controlsEnabled = true;
  emit();
  assert.equal(button.disabled, false);
  assert.equal(switchInput.disabled, false);
  assert.equal(sliderInput.disabled, false);
  assert.equal(selectInput.disabled, false);
  button.dispatch('click');
  await settle();
  assert.equal(calls.length, 1);
  assert.equal(byClass(buttonHandle.element, 'widget-status')[0].textContent, 'Commande terminée.');
});

test('échec d’une commande : l’interrupteur, le curseur et le sélecteur reviennent à l’état réel', async () => {
  const state = makeState({
    devices: {
      sw: { deviceId: 'sw', state: { on: false } },
      sl: { deviceId: 'sl', state: { position: 20 } },
      se: { deviceId: 'se', state: { mode: 'confort' } },
    },
  });
  const { ctx } = makeContext({
    state,
    waitOutcome: () => ({ status: 'failed', error: { message: 'Refusé' } }),
  });
  const sw = renderer.renderWidget({ id: 'sw', type: 'switch', deviceId: 'sw', label: 'SW' }, ctx);
  const sl = renderer.renderWidget(
    {
      id: 'sl',
      type: 'slider',
      deviceId: 'sl',
      label: 'SL',
      action: 'setPosition',
      minimum: 0,
      maximum: 100,
    },
    ctx,
  );
  const se = renderer.renderWidget(
    {
      id: 'se',
      type: 'select',
      deviceId: 'se',
      label: 'SE',
      action: 'setMode',
      options: [
        { value: 'confort', label: 'Confort' },
        { value: 'eco', label: 'Éco' },
      ],
    },
    ctx,
  );
  const swInput = byClass(sw.element, 'widget-switch-input')[0];
  const slInput = byClass(sl.element, 'widget-slider-input')[0];
  const seInput = byClass(se.element, 'widget-select-input')[0];
  swInput.checked = true;
  swInput.dispatch('change');
  slInput.value = '80';
  slInput.dispatch('input');
  slInput.dispatch('change');
  seInput.value = 'eco';
  seInput.dispatch('change');
  await settle();
  assert.equal(swInput.checked, false);
  assert.equal(slInput.value, '20');
  assert.equal(byClass(sl.element, 'widget-slider-value')[0].textContent, '20');
  assert.equal(seInput.value, 'confort');
  for (const handle of [sw, sl, se]) {
    assert.equal(byClass(handle.element, 'widget-status')[0].textContent, 'Échec : Refusé');
  }
  assert.equal(swInput.disabled, false);
  assert.equal(slInput.disabled, false);
  assert.equal(seInput.disabled, false);
});

test('commande déjà terminée dans l’ACK : aucune attente d’événement', async () => {
  const { ctx, calls, waits } = makeContext({
    execute: async () => ({ commandId: 'cmd_now', status: 'done' }),
  });
  const handle = renderer.renderWidget(
    { id: 'b', type: 'button_action', label: 'Action', target: { kind: 'device', id: 'd' } },
    ctx,
  );
  byClass(handle.element, 'widget-button')[0].dispatch('click');
  await settle();
  assert.equal(calls.length, 1);
  assert.deepEqual(waits, []);
  assert.equal(byClass(handle.element, 'widget-status')[0].textContent, 'Commande terminée.');
});

test('formatage des résultats partiels', () => {
  assert.deepEqual(
    common.formatCommandOutcome({
      status: 'partial',
      results: [
        { target: 'a', status: 'done' },
        { target: 'b', status: 'failed' },
      ],
    }),
    { message: 'Échec partiel : 1/2 (b).', state: 'error' },
  );
  assert.deepEqual(
    common.formatCommandOutcome({ status: 'partial', results: [{ target: 'a', status: 'done' }] }),
    { message: 'Commande terminée partiellement.', state: 'ok' },
  );
});

test('destruction : les abonnements des widgets sont retirés', () => {
  const { ctx, listenerCount } = makeContext();
  const group = renderer.renderWidget(
    {
      id: 'tg',
      type: 'tile_group',
      items: [
        { id: 'a', type: 'button_action', label: 'A', target: { kind: 'device', id: 'd' } },
        { id: 'b', type: 'button_action', label: 'B', target: { kind: 'device', id: 'd' } },
      ],
    },
    ctx,
  );
  const sw = renderer.renderWidget({ id: 'sw', type: 'switch', deviceId: 'd', label: 'SW' }, ctx);
  assert.equal(listenerCount(), 3);
  group.destroy();
  assert.equal(listenerCount(), 1);
  sw.destroy();
  assert.equal(listenerCount(), 0);
});
