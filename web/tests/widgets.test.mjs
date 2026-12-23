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
  rooms = {},
  scenes = {},
  groups = {},
  macros = {},
  actions = {},
  cameras = {},
  floorplans = {},
  controlsEnabled = true,
} = {}) {
  return {
    data: { devices, rooms, scenes, groups, macros, actions, cameras, floorplans, commands: {} },
    connection: { controlsEnabled },
  };
}

function makeContext(options = {}) {
  const state = options.state ?? makeState();
  const calls = [];
  const waits = [];
  const navigations = [];
  const listeners = new Set();
  let counter = 0;
  const ctx = {
    role: options.role ?? 'pilotage',
    getState: () => state,
    subscribe: (listener) => {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    navigate: async (target) => {
      navigations.push(target);
      if (options.navigate) return options.navigate(target);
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
    navigations,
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
let filters;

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
  filters = await vite.ssrLoadModule('/src/store/filters.ts');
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
    [
      'button_action',
      'list_filter',
      'plan',
      'scene_button',
      'select',
      'slider',
      'switch',
      'tile_group',
    ],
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

function makeNavigationState() {
  return makeState({
    rooms: {
      salon: { roomId: 'salon', name: 'Salon' },
      cuisine: { roomId: 'cuisine', name: 'Cuisine' },
      chambre: { roomId: 'chambre', name: 'Chambre' },
    },
    devices: {
      'salon-lampe-01': {
        deviceId: 'salon-lampe-01',
        name: 'Lampe salon',
        type: 'light',
        roomId: 'salon',
        capabilities: ['on', 'off', 'toggle'],
        state: { on: true },
        online: true,
      },
      'salon-prise-01': {
        deviceId: 'salon-prise-01',
        name: 'Prise salon',
        type: 'plug',
        roomId: 'salon',
        capabilities: ['on', 'off'],
        state: { on: false },
        online: true,
      },
      'cuisine-lampe-01': {
        deviceId: 'cuisine-lampe-01',
        name: 'Lampe cuisine',
        type: 'light',
        roomId: 'cuisine',
        capabilities: ['toggle'],
        state: { on: true },
        online: true,
      },
      'chambre-volet-01': {
        deviceId: 'chambre-volet-01',
        name: 'Volet chambre',
        type: 'shutter',
        roomId: 'chambre',
        capabilities: ['open', 'close', 'stop'],
        state: { on: false },
        online: true,
      },
    },
    scenes: {
      'scene-soir': { sceneId: 'scene-soir', name: 'Soirée', requiresConfirmation: false },
      'scene-risque': { sceneId: 'scene-risque', name: 'Risque', riskLevel: 'high' },
    },
    groups: {
      'grp-salon': { groupId: 'grp-salon', name: 'Groupe salon', requiresConfirmation: false },
    },
    macros: {
      'macro-nuit': { macroId: 'macro-nuit', name: 'Nuit', requiresConfirmation: false },
    },
    actions: {
      'device.toggle': {
        actionId: 'device.toggle',
        label: 'Basculer un appareil',
        targetType: 'device',
        description: 'Change l’état on/off.',
        riskLevel: 'low',
        roles: ['pilotage'],
      },
    },
    cameras: {
      'cam-salon': { cameraId: 'cam-salon', name: 'Caméra salon', roomId: 'salon', online: true, private: false },
    },
    floorplans: {
      '0': {
        floorId: '0',
        name: 'Rez-de-chaussée',
        version: 1,
        width: 10,
        height: 8,
        rooms: [
          { roomId: 'salon', name: 'Salon', x: 0, y: 0, width: 6, height: 8 },
          { roomId: 'cuisine', name: 'Cuisine', x: 6, y: 0, width: 4, height: 4 },
        ],
        items: [
          { id: 'i1', type: 'furniture', name: 'Canapé', x: 1, y: 1, width: 2, height: 1 },
          {
            id: 'i2',
            type: 'device',
            name: 'Lampe salon',
            deviceId: 'salon-lampe-01',
            roomId: 'salon',
            x: 3,
            y: 2,
            width: 1,
            height: 1,
          },
          {
            id: 'i3',
            type: 'device',
            name: 'Prise salon',
            deviceId: 'salon-prise-01',
            roomId: 'salon',
            x: 4,
            y: 3,
            width: 1,
            height: 1,
          },
        ],
      },
    },
  });
}

function byAria(root, tagName, label) {
  return all(
    root,
    (node) => node.tagName === tagName && node.getAttribute('aria-label') === label,
  )[0];
}

test('preset de boutons : chaque bouton lance la bonne action (UI-12)', async () => {
  const state = makeNavigationState();
  const { ctx, calls, waits } = makeContext({ state });
  const handle = renderer.renderWidget(
    {
      id: 'preset',
      type: 'tile_group',
      title: 'Presets',
      items: [
        {
          id: 'p1',
          type: 'button_action',
          label: 'Lampe',
          target: { kind: 'device', id: 'salon-lampe-01', action: 'on' },
        },
        { id: 'p2', type: 'button_action', label: 'Soirée', target: { kind: 'scene', id: 'scene-soir' } },
        { id: 'p3', type: 'button_action', label: 'Groupe salon', target: { kind: 'group', id: 'grp-salon' } },
        { id: 'p4', type: 'button_action', label: 'Nuit', target: { kind: 'macro', id: 'macro-nuit' } },
      ],
    },
    ctx,
  );
  const buttons = byClass(handle.element, 'widget-button');
  assert.deepEqual(
    buttons.map((button) => button.textContent),
    ['Lampe', 'Soirée', 'Groupe salon', 'Nuit'],
  );
  for (const button of buttons) button.dispatch('click');
  await settle();
  assert.deepEqual(
    calls.map((call) => [call.kind, call.deviceId ?? call.sceneId ?? call.groupId ?? call.macroId, call.action]),
    [
      ['device', 'salon-lampe-01', 'on'],
      ['scene', 'scene-soir', undefined],
      ['group', 'grp-salon', undefined],
      ['macro', 'macro-nuit', undefined],
    ],
  );
  assert.deepEqual(waits, ['cmd_1', 'cmd_2', 'cmd_3', 'cmd_4']);
  handle.destroy?.();
});

test('plan : clic sur un appareil ouvre sa commande (UI-13)', async () => {
  const state = makeNavigationState();
  const { ctx, calls, waits, emit, listenerCount } = makeContext({ state });
  const handle = renderer.renderWidget(
    { id: 'plan-1', type: 'plan', floor: '0', title: 'Rez-de-chaussée' },
    ctx,
  );
  const root = handle.element;
  assert.equal(byClass(root, 'plan-room').length, 2);
  assert.equal(byClass(root, 'plan-item-device').length, 2);
  assert.match(root.textContent, /Rez-de-chaussée/);

  const lamp = byClass(root, 'plan-item-device').find(
    (button) => button.getAttribute('data-device-id') === 'salon-lampe-01',
  );
  assert.ok(lamp);
  lamp.dispatch('click');
  const panel = byClass(root, 'plan-view-device')[0];
  assert.ok(panel, 'panneau appareil absent');
  assert.match(panel.textContent, /Lampe salon/);
  assert.match(panel.textContent, /Salon/);
  assert.match(panel.textContent, /Allumé/);
  const commandButtons = byClass(panel, 'widget-button');
  assert.deepEqual(
    commandButtons.map((button) => button.textContent),
    ['Allumer', 'Éteindre', 'Basculer'],
  );

  const onButton = commandButtons.find((button) => button.textContent === 'Allumer');
  onButton.dispatch('click');
  await settle();
  assert.equal(calls.length, 1);
  assert.equal(calls[0].kind, 'device');
  assert.equal(calls[0].deviceId, 'salon-lampe-01');
  assert.equal(calls[0].action, 'on');
  assert.deepEqual(waits, ['cmd_1']);
  assert.match(panel.textContent, /Commande terminée/);

  state.data.devices['salon-lampe-01'].state.on = false;
  emit();
  assert.match(panel.textContent, /Éteint/);
  assert.doesNotMatch(panel.textContent, /Allumé/);
  assert.equal(byClass(panel, 'widget-button').length, 3);

  const close = all(panel, (node) => node.tagName === 'BUTTON' && node.textContent === 'Fermer')[0];
  assert.ok(close);
  close.dispatch('click');
  assert.equal(byClass(root, 'plan-view').length, 0);
  handle.destroy?.();
  assert.equal(listenerCount(), 0);
});

test('plan : clic sur une pièce liste ses appareils puis ouvre leur commande (UI-13)', () => {
  const state = makeNavigationState();
  const { ctx } = makeContext({ state });
  const handle = renderer.renderWidget({ id: 'plan-room', type: 'plan', floor: '0' }, ctx);
  const root = handle.element;
  const roomButton = byClass(root, 'plan-room').find(
    (button) => button.getAttribute('data-room-id') === 'salon',
  );
  roomButton.dispatch('click');
  const roomPanel = byClass(root, 'plan-view-room')[0];
  assert.ok(roomPanel);
  assert.match(roomPanel.textContent, /Salon/);
  assert.match(roomPanel.textContent, /2 appareils/);
  const rows = byClass(roomPanel, 'plan-view-row');
  assert.equal(rows.length, 2);
  const lampRow = rows.find((row) => row.getAttribute('data-device-id') === 'salon-lampe-01');
  lampRow.dispatch('click');
  assert.equal(byClass(root, 'plan-view-room').length, 0);
  assert.match(byClass(root, 'plan-view-device')[0].textContent, /Lampe salon/);
  handle.destroy?.();
});

test('plan : clic appareil ouvre l’écran cible en mode layout (UI-13)', async () => {
  const state = makeNavigationState();
  const { ctx, navigations } = makeContext({ state });
  const handle = renderer.renderWidget(
    {
      id: 'plan-layout',
      type: 'plan',
      floor: '0',
      onDeviceClick: 'layout',
      targetLayoutId: 'salon-detail',
    },
    ctx,
  );
  byClass(handle.element, 'plan-item-device')[0].dispatch('click');
  await settle();
  assert.deepEqual(navigations, [{ kind: 'layout', layoutId: 'salon-detail' }]);
  assert.equal(byClass(handle.element, 'plan-view').length, 0);
  assert.equal(byClass(handle.element, 'widget-status')[0].textContent, '');

  const missing = renderer.renderWidget(
    { id: 'plan-sans-cible', type: 'plan', floor: '0', onDeviceClick: 'layout' },
    ctx,
  );
  byClass(missing.element, 'plan-item-device')[0].dispatch('click');
  await settle();
  assert.equal(navigations.length, 1);
  assert.match(byClass(missing.element, 'widget-status')[0].textContent, /Écran cible manquant/);

  const failing = makeContext({
    state,
    navigate: async () => {
      throw new Error('Écran introuvable');
    },
  });
  const rejected = renderer.renderWidget(
    {
      id: 'plan-cible-ko',
      type: 'plan',
      floor: '0',
      onDeviceClick: 'layout',
      targetLayoutId: 'absent',
    },
    failing.ctx,
  );
  byClass(rejected.element, 'plan-item-device')[0].dispatch('click');
  await settle();
  assert.match(
    byClass(rejected.element, 'widget-status')[0].textContent,
    /Écran cible indisponible : Écran introuvable/,
  );
  const noNavigate = makeContext({ state });
  delete noNavigate.ctx.navigate;
  const unavailable = renderer.renderWidget(
    {
      id: 'plan-sans-navigation',
      type: 'plan',
      floor: '0',
      onDeviceClick: 'layout',
      targetLayoutId: 'salon-detail',
    },
    noNavigate.ctx,
  );
  byClass(unavailable.element, 'plan-item-device')[0].dispatch('click');
  await settle();
  assert.match(byClass(unavailable.element, 'widget-status')[0].textContent, /Navigation indisponible/);
  handle.destroy?.();
  missing.destroy?.();
  rejected.destroy?.();
  unavailable.destroy?.();
});

test('plan : données absentes, mise à jour dynamique et destruction', () => {
  const state = makeState({ floorplans: {} });
  const { ctx, emit, listenerCount } = makeContext({ state });
  const handle = renderer.renderWidget({ id: 'plan-vide', type: 'plan', floor: '0' }, ctx);
  assert.match(byClass(handle.element, 'plan-empty')[0].textContent, /indisponible/);
  state.data.floorplans['0'] = {
    floorId: '0',
    name: 'Plan test',
    version: 1,
    width: 10,
    height: 5,
    rooms: [{ roomId: 'salon', name: 'Salon', x: 0, y: 0, width: 5, height: 5 }],
    items: [],
  };
  emit();
  assert.equal(byClass(handle.element, 'plan-room').length, 1);
  assert.equal(byClass(handle.element, 'plan-room')[0].style.getPropertyValue('width'), '50.00%');

  state.data.floorplans['0'] = { floorId: '0', width: 10, height: 8, rooms: [], items: [] };
  emit();
  assert.match(byClass(handle.element, 'plan-empty')[0].textContent, /Plan vide/);

  state.data.floorplans['0'] = {
    floorId: '0',
    width: 10,
    height: 8,
    rooms: [],
    items: [
      {
        id: 'bord',
        type: 'device',
        deviceId: 'salon-lampe-01',
        name: 'Lampe',
        x: 0,
        y: 0,
        width: 0.6,
        height: 0.6,
      },
    ],
  };
  emit();
  const borderDevice = byClass(handle.element, 'plan-item-device')[0];
  assert.match(borderDevice.style.getPropertyValue('left'), /^clamp\(44px, 3\.00%, calc\(100% - 44px\)\)$/);
  assert.match(borderDevice.style.getPropertyValue('top'), /^clamp\(16px, 3\.75%, calc\(100% - 16px\)\)$/);

  state.data.floorplans['0'] = {
    floorId: '0',
    width: 0,
    height: -2,
    rooms: [{ roomId: 'salon', name: 'Salon', x: 0, y: 0, width: 5, height: 5 }],
    items: [],
  };
  emit();
  assert.equal(byClass(handle.element, 'plan-stage')[0].style.getPropertyValue('aspect-ratio'), '1 / 1');
  handle.destroy?.();
  assert.equal(listenerCount(), 0);

  const invalid = renderer.renderWidget({ id: 'plan-invalide', type: 'plan' }, ctx);
  assert.match(invalid.element.textContent, /étage invalide/);
});

test('liste : filtres pièce, type, état et recherche combinés (UI-14)', () => {
  const state = makeNavigationState();
  const { ctx } = makeContext({ state });
  const handle = renderer.renderWidget(
    { id: 'liste-1', type: 'list_filter', source: 'devices' },
    ctx,
  );
  const root = handle.element;
  const names = () => byClass(root, 'list-filter-item-name').map((node) => node.textContent);
  assert.deepEqual(names(), ['Lampe cuisine', 'Lampe salon', 'Prise salon', 'Volet chambre']);

  const room = byAria(root, 'SELECT', 'Pièce');
  const type = byAria(root, 'SELECT', 'Type');
  const stateSelect = byAria(root, 'SELECT', 'État');
  const search = byClass(root, 'list-filter-search')[0];
  assert.ok(room && type && stateSelect && search);

  room.value = 'salon';
  room.dispatch('change');
  assert.deepEqual(names(), ['Lampe salon', 'Prise salon']);

  type.value = 'light';
  type.dispatch('change');
  assert.deepEqual(names(), ['Lampe salon']);

  stateSelect.value = 'on';
  stateSelect.dispatch('change');
  assert.deepEqual(names(), ['Lampe salon']);

  stateSelect.value = 'off';
  stateSelect.dispatch('change');
  assert.deepEqual(names(), []);
  assert.match(root.textContent, /Aucun résultat/);

  stateSelect.value = '';
  stateSelect.dispatch('change');
  type.value = '';
  type.dispatch('change');
  room.value = '';
  room.dispatch('change');
  search.value = 'lampe';
  search.dispatch('input');
  assert.deepEqual(names(), ['Lampe cuisine', 'Lampe salon']);

  room.value = 'salon';
  room.dispatch('change');
  assert.deepEqual(names(), ['Lampe salon']);
  assert.equal(byClass(root, 'list-filter-count')[0].textContent, '1 résultat');

  stateSelect.value = 'online';
  stateSelect.dispatch('change');
  assert.deepEqual(names(), ['Lampe salon']);
  stateSelect.value = 'offline';
  stateSelect.dispatch('change');
  assert.deepEqual(names(), []);

  const byRoom = renderer.renderWidget(
    { id: 'liste-tri', type: 'list_filter', source: 'devices', sort: 'room' },
    makeContext({ state }).ctx,
  );
  assert.deepEqual(
    byClass(byRoom.element, 'list-filter-item-name').map((node) => node.textContent),
    ['Volet chambre', 'Lampe cuisine', 'Lampe salon', 'Prise salon'],
  );
  handle.destroy?.();
  byRoom.destroy?.();
});

test('liste : filtres fixes et source invalide', () => {
  const state = makeNavigationState();
  const { ctx } = makeContext({ state });
  const fixed = renderer.renderWidget(
    {
      id: 'liste-fixe',
      type: 'list_filter',
      source: 'devices',
      filters: { roomId: 'salon', state: 'on' },
      allowFilterChange: false,
    },
    ctx,
  );
  assert.equal(byClass(fixed.element, 'list-filter-controls').length, 0);
  assert.deepEqual(
    byClass(fixed.element, 'list-filter-item-name').map((node) => node.textContent),
    ['Lampe salon'],
  );
  const invalid = renderer.renderWidget(
    { id: 'liste-invalide', type: 'list_filter', source: 'inconnue' },
    ctx,
  );
  assert.match(invalid.element.textContent, /Source de liste invalide/);
  fixed.destroy?.();
});

test('liste : clic appareil, scène avec confirmation, action et caméra', async () => {
  const state = makeNavigationState();
  const { ctx, calls, waits } = makeContext({ state });
  const devices = renderer.renderWidget(
    { id: 'liste-devices', type: 'list_filter', source: 'devices' },
    ctx,
  );
  const lamp = byClass(devices.element, 'list-filter-item').find(
    (button) => button.getAttribute('data-item-id') === 'salon-lampe-01',
  );
  lamp.dispatch('click');
  assert.ok(byClass(devices.element, 'plan-view-device')[0]);
  assert.match(byClass(devices.element, 'plan-view-device')[0].textContent, /Lampe salon/);

  const scenes = renderer.renderWidget(
    { id: 'liste-scenes', type: 'list_filter', source: 'scenes' },
    ctx,
  );
  const sceneItems = byClass(scenes.element, 'list-filter-item');
  assert.deepEqual(
    sceneItems.map((button) => button.getAttribute('data-item-id')),
    ['scene-risque', 'scene-soir'],
  );
  const soir = sceneItems.find((button) => button.getAttribute('data-item-id') === 'scene-soir');
  soir.dispatch('click');
  let panel = byClass(scenes.element, 'plan-view-scene')[0];
  assert.ok(panel);
  const launch = all(panel, (node) => node.tagName === 'BUTTON' && node.textContent === 'Lancer la scène')[0];
  assert.ok(launch);
  launch.dispatch('click');
  await settle();
  assert.equal(calls.length, 1);
  assert.equal(calls[0].kind, 'scene');
  assert.equal(calls[0].sceneId, 'scene-soir');
  assert.deepEqual(waits, ['cmd_1']);
  assert.match(panel.textContent, /Commande terminée/);

  const risque = byClass(scenes.element, 'list-filter-item').find(
    (button) => button.getAttribute('data-item-id') === 'scene-risque',
  );
  risque.dispatch('click');
  panel = byClass(scenes.element, 'plan-view-scene')[0];
  const riskyLaunch = all(panel, (node) => node.tagName === 'BUTTON' && node.textContent === 'Lancer la scène')[0];
  riskyLaunch.dispatch('click');
  const confirmBox = byClass(panel, 'widget-confirm')[0];
  assert.ok(confirmBox);
  assert.equal(confirmBox.hidden, false);
  assert.equal(calls.length, 1);
  const confirmButton = all(confirmBox, (node) => node.tagName === 'BUTTON' && node.textContent === 'Confirmer')[0];
  confirmButton.dispatch('click');
  await settle();
  assert.equal(calls.length, 2);
  assert.equal(calls[1].confirm, true);

  const actions = renderer.renderWidget(
    { id: 'liste-actions', type: 'list_filter', source: 'actions' },
    ctx,
  );
  const actionItem = byClass(actions.element, 'list-filter-item')[0];
  assert.match(actionItem.textContent, /Basculer un appareil/);
  actionItem.dispatch('click');
  const actionPanel = byClass(actions.element, 'plan-view-action')[0];
  assert.ok(actionPanel);
  assert.match(actionPanel.textContent, /Risque : low/);
  assert.equal(byClass(actionPanel, 'widget-button').length, 0);

  const cameras = renderer.renderWidget(
    { id: 'liste-cameras', type: 'list_filter', source: 'cameras' },
    ctx,
  );
  const cameraItem = byClass(cameras.element, 'list-filter-item')[0];
  assert.match(cameraItem.textContent, /Caméra salon/);
  cameraItem.dispatch('click');
  assert.match(byClass(cameras.element, 'plan-view-camera')[0].textContent, /En ligne/);

  devices.destroy?.();
  scenes.destroy?.();
  actions.destroy?.();
  cameras.destroy?.();
});

test('liste : DOM stable quand les options ne changent pas', () => {
  const state = makeNavigationState();
  const { ctx, emit } = makeContext({ state });
  const handle = renderer.renderWidget(
    { id: 'liste-stable', type: 'list_filter', source: 'devices' },
    ctx,
  );
  const room = byAria(handle.element, 'SELECT', 'Pièce');
  const type = byAria(handle.element, 'SELECT', 'Type');
  const roomFirst = room.children[0];
  const typeFirst = type.children[0];
  const search = byClass(handle.element, 'list-filter-search')[0];

  search.value = 'lampe';
  search.dispatch('input');
  assert.equal(room.children[0], roomFirst);
  assert.equal(type.children[0], typeFirst);

  emit();
  assert.equal(room.children[0], roomFirst);
  assert.equal(type.children[0], typeFirst);
  assert.equal(room.value, '');

  state.data.rooms['garage'] = { roomId: 'garage', name: 'Garage' };
  emit();
  assert.ok(room.children.some((child) => child.getAttribute('value') === 'garage'));
  assert.notEqual(room.children[0], roomFirst);
  handle.destroy?.();
});

test('nouvel appareil simulé et nouvelle action apparaissent sans modifier le code (UI-23)', () => {
  const state = makeNavigationState();
  const { ctx, emit, listenerCount } = makeContext({ state });
  const handle = renderer.renderWidget(
    { id: 'liste-dynamique', type: 'list_filter', source: 'devices' },
    ctx,
  );
  const names = () => byClass(handle.element, 'list-filter-item-name').map((node) => node.textContent);
  assert.deepEqual(names(), ['Lampe cuisine', 'Lampe salon', 'Prise salon', 'Volet chambre']);

  state.data.devices['garage-capteur-01'] = {
    deviceId: 'garage-capteur-01',
    name: 'Capteur garage',
    type: 'sensor',
    roomId: 'garage',
    capabilities: [],
    state: { on: false },
    online: true,
  };
  state.data.rooms['garage'] = { roomId: 'garage', name: 'Garage' };
  emit();
  assert.deepEqual(names(), ['Capteur garage', 'Lampe cuisine', 'Lampe salon', 'Prise salon', 'Volet chambre']);
  const typeSelect = byAria(handle.element, 'SELECT', 'Type');
  const roomSelect = byAria(handle.element, 'SELECT', 'Pièce');
  assert.ok(
    typeSelect.children.some((child) => child.getAttribute('value') === 'sensor'),
    'nouveau type absent du filtre',
  );
  assert.ok(
    roomSelect.children.some((child) => child.getAttribute('value') === 'garage'),
    'nouvelle pièce absente du filtre',
  );

  const actions = renderer.renderWidget(
    { id: 'liste-catalogue', type: 'list_filter', source: 'actions' },
    ctx,
  );
  assert.deepEqual(
    byClass(actions.element, 'list-filter-item-name').map((node) => node.textContent),
    ['Basculer un appareil'],
  );
  state.data.actions['scene.run'] = {
    actionId: 'scene.run',
    label: 'Lancer une scène',
    targetType: 'scene',
    description: 'Exécute une scène.',
    riskLevel: 'medium',
  };
  emit();
  assert.deepEqual(
    byClass(actions.element, 'list-filter-item-name').map((node) => node.textContent),
    ['Basculer un appareil', 'Lancer une scène'],
  );
  handle.destroy?.();
  actions.destroy?.();
  assert.equal(listenerCount(), 0);
});

test('filtres : magasin local, sources et états', () => {
  const data = makeNavigationState().data;
  const store = new filters.ListFilterStore({ roomId: 'salon', q: '   ' });
  let changes = 0;
  const unsubscribe = store.subscribe(() => {
    changes += 1;
  });
  assert.deepEqual(store.get(), { roomId: 'salon', type: '', state: '', q: '' });
  store.set({ type: 'light' });
  assert.deepEqual(store.get(), { roomId: 'salon', type: 'light', state: '', q: '' });
  assert.equal(changes, 1);
  store.set({ type: 'light' });
  assert.equal(changes, 1);
  store.set({ q: ' lampe ' });
  assert.equal(store.get().q, 'lampe');
  assert.equal(changes, 2);
  unsubscribe();
  store.set({ q: 'x' });
  assert.equal(changes, 2);

  const onItems = filters.filterSourceItems(
    data,
    'devices',
    { roomId: '', type: '', state: 'on', q: '' },
    'name',
  );
  assert.deepEqual(
    onItems.map((item) => item.id),
    ['cuisine-lampe-01', 'salon-lampe-01'],
  );
  const options = filters.filterOptions(data, 'devices');
  assert.ok(options.rooms.some((option) => option.value === 'chambre'));
  assert.ok(options.types.some((option) => option.value === 'shutter'));
  assert.ok(options.states.some((option) => option.value === 'off'));

  const cameras = filters.filterSourceItems(
    data,
    'cameras',
    { roomId: 'salon', type: '', state: 'online', q: 'salon' },
    'name',
  );
  assert.deepEqual(
    cameras.map((item) => item.id),
    ['cam-salon'],
  );
  data.groups['grp-risque'] = {
    groupId: 'grp-risque',
    name: 'Groupe risque',
    requiresConfirmation: true,
  };
  const groups = filters.filterSourceItems(
    data,
    'groups',
    { roomId: '', type: '', state: 'ready', q: 'salon' },
    'name',
  );
  assert.deepEqual(
    groups.map((item) => item.id),
    ['grp-salon'],
  );
  const riskyGroups = filters.filterSourceItems(
    data,
    'groups',
    { roomId: '', type: '', state: 'confirmation', q: '' },
    'name',
  );
  assert.deepEqual(
    riskyGroups.map((item) => item.id),
    ['grp-risque'],
  );
  const riskyScenes = filters.filterSourceItems(
    data,
    'scenes',
    { roomId: '', type: '', state: 'high', q: 'risque' },
    'name',
  );
  assert.deepEqual(
    riskyScenes.map((item) => item.id),
    ['scene-risque'],
  );
});
