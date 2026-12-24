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
    this.attributes.set(name, String(value));
    if (name === 'type') this.type = String(value);
    if (name === 'value') this.value = String(value);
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

  dispatch(type) {
    const event = { type, target: this, currentTarget: this, preventDefault() {} };
    for (const listener of this.listeners.get(type) ?? []) listener(event);
  }

  focus() {}
}

class FakeDocument {
  createElement(tag) {
    return new FakeElement(tag);
  }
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

function byAttr(root, attr, value) {
  return all(root, (node) => node.getAttribute(attr) === value);
}

function byClass(root, name) {
  return all(root, (node) =>
    (node.getAttribute('class') ?? '').split(/\s+/).filter(Boolean).includes(name),
  );
}

async function settle(ms = 5) {
  await new Promise((resolve) => setTimeout(resolve, ms));
}

let vite;
let layoutApi;
let palette;
let editorModule;
let tokensModule;
let auditModule;
let groupsModule;
let macrosModule;
let authModule;

before(async () => {
  globalThis.document = new FakeDocument();
  vite = await createServer({
    configFile: false,
    root: process.cwd(),
    server: { middlewareMode: true },
    appType: 'custom',
    logLevel: 'silent',
  });
  layoutApi = await vite.ssrLoadModule('/src/admin/layout-api.ts');
  palette = await vite.ssrLoadModule('/src/admin/widget-palette.ts');
  editorModule = await vite.ssrLoadModule('/src/admin/layout-editor.ts');
  tokensModule = await vite.ssrLoadModule('/src/admin/tokens-view.ts');
  auditModule = await vite.ssrLoadModule('/src/admin/audit-view.ts');
  groupsModule = await vite.ssrLoadModule('/src/admin/groups-view.ts');
  macrosModule = await vite.ssrLoadModule('/src/admin/macros-view.ts');
  authModule = await vite.ssrLoadModule('/src/api/auth.ts');
});

after(async () => {
  await vite?.close();
  delete globalThis.document;
});

function createFakeApi(initialLayouts = []) {
  const layouts = initialLayouts.map((layout) => JSON.parse(JSON.stringify(layout)));
  const calls = [];
  let counter = 1;

  return {
    calls,
    layouts,
    async list() {
      return JSON.parse(JSON.stringify(layouts));
    },
    async create(draft) {
      const payload = layoutApi.buildLayoutPayload(draft);
      calls.push({ kind: 'create', draft: JSON.parse(JSON.stringify(draft)), payload });
      const layout = {
        layoutId: `layout_platine_entree_${counter++}`,
        ...payload,
        revision: 1,
      };
      layouts.push(layout);
      return JSON.parse(JSON.stringify(layout));
    },
    async update(draft) {
      const payload = layoutApi.buildLayoutPayload(draft, { includeRevision: true });
      calls.push({ kind: 'update', draft: JSON.parse(JSON.stringify(draft)), payload });
      const index = layouts.findIndex((item) => item.layoutId === draft.layoutId);
      if (index < 0) throw new Error('introuvable');
      const updated = {
        ...layouts[index],
        ...payload,
        revision: (draft.revision ?? 1) + 1,
      };
      layouts[index] = updated;
      return JSON.parse(JSON.stringify(updated));
    },
    async remove(layoutId) {
      calls.push({ kind: 'remove', layoutId });
      const index = layouts.findIndex((item) => item.layoutId === layoutId);
      if (index >= 0) layouts.splice(index, 1);
    },
    async duplicate(layoutId, name) {
      calls.push({ kind: 'duplicate', layoutId, name });
      const source = layouts.find((item) => item.layoutId === layoutId);
      if (!source) throw new Error('introuvable');
      const copy = {
        ...JSON.parse(JSON.stringify(source)),
        layoutId: `layout_${counter++}`,
        name,
        revision: 1,
        isDefault: false,
      };
      layouts.push(copy);
      return JSON.parse(JSON.stringify(copy));
    },
  };
}

test('la palette construit les widgets valides du contrat', () => {
  const button = palette.buildWidget(
    'button_action',
    {
      label: 'Lampe salon',
      targetKind: 'device',
      targetId: 'salon-lampe-01',
      targetAction: 'toggle',
      requiresConfirmation: false,
      size: 'normal',
      color: '',
    },
    'bouton_1',
  );
  assert.deepEqual(button.errors, {});
  assert.deepEqual(button.widget, {
    id: 'bouton_1',
    type: 'button_action',
    label: 'Lampe salon',
    target: { kind: 'device', id: 'salon-lampe-01', action: 'toggle' },
    requiresConfirmation: false,
    size: 'normal',
  });

  const plan = palette.buildWidget(
    'plan',
    { floor: '0', title: 'Rez-de-chaussée', onDeviceClick: 'popup', targetLayoutId: '' },
    'plan_1',
  );
  assert.deepEqual(plan.widget, {
    id: 'plan_1',
    type: 'plan',
    floor: '0',
    onDeviceClick: 'popup',
    title: 'Rez-de-chaussée',
  });

  const list = palette.buildWidget(
    'list_filter',
    {
      source: 'devices',
      title: 'Appareils',
      allowFilterChange: true,
      sort: 'name',
      roomId: '',
      type: '',
      state: '',
      q: '',
    },
    'liste_1',
  );
  assert.deepEqual(list.widget, {
    id: 'liste_1',
    type: 'list_filter',
    source: 'devices',
    allowFilterChange: true,
    sort: 'name',
    title: 'Appareils',
  });

  const talk = palette.buildWidget('push_to_talk', { label: 'Parler' }, 'parler_1');
  assert.deepEqual(talk.widget, { id: 'parler_1', type: 'push_to_talk', label: 'Parler' });

  const invalid = palette.buildWidget(
    'button_action',
    { label: '', targetKind: 'device', targetId: '', targetAction: '', size: 'normal' },
    'bouton_2',
  );
  assert.equal(invalid.widget, null);
  assert.ok(invalid.errors.label);
  assert.ok(invalid.errors.targetId);
  assert.equal(palette.widgetSummary(button.widget), 'Lampe salon → device:salon-lampe-01');
});

test('payload d’écran : rôle vide omis, mode vide envoyé en mise à jour, révision en mise à jour', () => {
  const draft = {
    layoutId: 'layout_platine',
    revision: 3,
    name: ' Platine entrée ',
    description: ' Écran de la platine d’entrée ',
    device: 'panel',
    role: '',
    mode: '',
    isDefault: false,
    widgets: [],
  };
  const createPayload = layoutApi.buildLayoutPayload(draft);
  assert.equal(createPayload.name, 'Platine entrée');
  assert.equal('role' in createPayload, false);
  assert.equal('mode' in createPayload, false);
  assert.equal('revision' in createPayload, false);
  const updatePayload = layoutApi.buildLayoutPayload(draft, { includeRevision: true });
  assert.equal(updatePayload.revision, 3);
  assert.equal(updatePayload.mode, '');
  const withRole = layoutApi.buildLayoutPayload({ ...draft, role: 'pilotage', mode: 'nuit' });
  assert.equal(withRole.role, 'pilotage');
  assert.equal(withRole.mode, 'nuit');
});

test('un administrateur crée « Platine entrée » avec bouton, plan, liste et bouton Parler', async () => {
  const api = createFakeApi();
  const editor = editorModule.createLayoutEditor({ onClose: () => {}, api });
  const root = editor.element;
  await settle();

  assert.equal(byClass(root, 'admin-layout-item').length, 0);
  byAttr(root, 'data-action', 'new-layout')[0].dispatch('click');

  const nameInput = byAttr(root, 'data-layout-field', 'name')[0];
  nameInput.value = 'Platine entrée';
  nameInput.dispatch('input');
  const descriptionInput = byAttr(root, 'data-layout-field', 'description')[0];
  descriptionInput.value = 'Écran de la platine d’entrée';
  descriptionInput.dispatch('input');
  const deviceSelect = byAttr(root, 'data-layout-field', 'device')[0];
  deviceSelect.value = 'panel';
  deviceSelect.dispatch('change');

  for (const type of ['button_action', 'plan', 'list_filter', 'push_to_talk']) {
    byAttr(root, 'data-widget-type', type)[0].dispatch('click');
  }
  assert.equal(byAttr(root, 'data-widget-id', 'bouton_1').length, 1);
  assert.equal(byAttr(root, 'data-widget-id', 'plan_1').length, 1);
  assert.equal(byAttr(root, 'data-widget-id', 'liste_1').length, 1);
  assert.equal(byAttr(root, 'data-widget-id', 'parler_1').length, 1);

  const buttonCard = byAttr(root, 'data-widget-id', 'bouton_1')[0];
  const buttonLabel = byAttr(buttonCard, 'data-widget-field', 'label')[0];
  buttonLabel.value = 'Lampe salon';
  buttonLabel.dispatch('input');
  const buttonTarget = byAttr(buttonCard, 'data-widget-field', 'targetId')[0];
  buttonTarget.value = 'salon-lampe-01';
  buttonTarget.dispatch('input');

  const planCard = byAttr(root, 'data-widget-id', 'plan_1')[0];
  const planTitle = byAttr(planCard, 'data-widget-field', 'title')[0];
  planTitle.value = 'Rez-de-chaussée';
  planTitle.dispatch('input');

  const listCard = byAttr(root, 'data-widget-id', 'liste_1')[0];
  const listTitle = byAttr(listCard, 'data-widget-field', 'title')[0];
  listTitle.value = 'Appareils';
  listTitle.dispatch('input');

  byAttr(root, 'data-action', 'save-layout')[0].dispatch('click');
  await settle(20);

  assert.equal(api.calls.length, 1);
  const call = api.calls[0];
  assert.equal(call.kind, 'create');
  assert.deepEqual(call.payload, {
    name: 'Platine entrée',
    description: 'Écran de la platine d’entrée',
    device: 'panel',
    widgets: [
      {
        id: 'bouton_1',
        type: 'button_action',
        label: 'Lampe salon',
        target: { kind: 'device', id: 'salon-lampe-01', action: 'toggle' },
        requiresConfirmation: false,
        size: 'normal',
      },
      {
        id: 'plan_1',
        type: 'plan',
        floor: '0',
        onDeviceClick: 'popup',
        title: 'Rez-de-chaussée',
      },
      {
        id: 'liste_1',
        type: 'list_filter',
        source: 'devices',
        allowFilterChange: true,
        sort: 'name',
        title: 'Appareils',
      },
      { id: 'parler_1', type: 'push_to_talk', label: 'Parler' },
    ],
    isDefault: false,
  });
  assert.equal('role' in call.payload, false);
  assert.equal('mode' in call.payload, false);

  assert.match(byClass(root, 'admin-status')[0].textContent, /enregistré \(révision 1\)/);
  const items = byClass(root, 'admin-layout-item');
  assert.equal(items.length, 1);
  assert.match(items[0].textContent, /Platine entrée/);
  assert.match(items[0].textContent, /Platine/);

  // Deuxième enregistrement : mise à jour avec la révision courante.
  const editName = byAttr(root, 'data-layout-field', 'name')[0];
  editName.value = 'Platine entrée 2';
  editName.dispatch('input');
  byAttr(root, 'data-action', 'save-layout')[0].dispatch('click');
  await settle(20);
  assert.equal(api.calls.length, 2);
  assert.equal(api.calls[1].kind, 'update');
  assert.equal(api.calls[1].payload.revision, 1);
  assert.equal(api.calls[1].payload.name, 'Platine entrée 2');
  assert.match(byClass(root, 'admin-status')[0].textContent, /révision 2/);

  editor.destroy();
});

test('l’éditeur signale les champs manquants et édite un écran existant', async () => {
  const existing = {
    layoutId: 'layout_accueil',
    name: 'Écran par défaut',
    description: 'Écran de base',
    device: 'any',
    revision: 4,
    widgets: [{ id: 'parler', type: 'push_to_talk', label: 'Parler' }],
    isDefault: true,
  };
  const api = createFakeApi([existing]);
  const editor = editorModule.createLayoutEditor({ onClose: () => {}, api });
  const root = editor.element;
  await settle();

  const items = byClass(root, 'admin-layout-item');
  assert.equal(items.length, 1);
  assert.match(items[0].textContent, /Écran par défaut/);
  assert.match(items[0].textContent, /Révision 4/);
  const deleteButton = byAttr(root, 'data-action', 'delete-layout')[0];
  assert.equal(deleteButton.disabled, true);

  // Création vide : erreur de validation affichée, aucun appel API.
  byAttr(root, 'data-action', 'new-layout')[0].dispatch('click');
  byAttr(root, 'data-action', 'save-layout')[0].dispatch('click');
  await settle();
  assert.equal(api.calls.length, 0);
  assert.equal(byClass(root, 'admin-errors')[0].hidden, false);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /nom de l’écran est obligatoire/i);

  // Édition d'un écran existant : révision conservée et envoyée.
  byAttr(root, 'data-action', 'edit-layout')[0].dispatch('click');
  assert.equal(byAttr(root, 'data-layout-field', 'name')[0].value, 'Écran par défaut');
  assert.equal(byAttr(root, 'data-layout-field', 'device')[0].value, 'any');
  assert.equal(byAttr(root, 'data-widget-id', 'parler').length, 1);
  const nameInput = byAttr(root, 'data-layout-field', 'name')[0];
  nameInput.value = 'Écran renommé';
  nameInput.dispatch('input');
  byAttr(root, 'data-action', 'save-layout')[0].dispatch('click');
  await settle(20);
  assert.equal(api.calls.length, 1);
  assert.equal(api.calls[0].kind, 'update');
  assert.equal(api.calls[0].payload.revision, 4);
  assert.equal(api.calls[0].payload.name, 'Écran renommé');
  assert.deepEqual(api.calls[0].payload.widgets, [
    { id: 'parler', type: 'push_to_talk', label: 'Parler' },
  ]);

  editor.destroy();
});

test('groupe de tuiles : plusieurs boutons conservés et relus sans perte', () => {
  const built = palette.buildWidget(
    'tile_group',
    {
      title: 'Raccourcis',
      columns: 3,
      itemsText: 'device:salon-lampe-01=Lampe salon\ngroup:salon=Salon',
    },
    'tuiles_1',
  );
  assert.deepEqual(built.errors, {});
  assert.equal(built.widget.columns, 3);
  assert.deepEqual(built.widget.items, [
    {
      id: 'tuiles_1_item_1',
      type: 'button_action',
      label: 'Lampe salon',
      target: { kind: 'device', id: 'salon-lampe-01' },
    },
    {
      id: 'tuiles_1_item_2',
      type: 'button_action',
      label: 'Salon',
      target: { kind: 'group', id: 'salon' },
    },
  ]);
  const parsed = palette.valuesFromWidget(built.widget);
  assert.equal(parsed.values.itemsText, 'device:salon-lampe-01=Lampe salon\ngroup:salon=Salon');
  assert.equal(palette.widgetSummary(built.widget), 'Raccourcis (2)');

  const badLines = palette.buildWidget(
    'tile_group',
    { title: '', columns: 2, itemsText: 'device salon-lampe-01' },
    'tuiles_2',
  );
  assert.equal(badLines.widget, null);
  assert.ok(badLines.errors.itemsText);
  const badColumns = palette.buildWidget(
    'tile_group',
    { title: '', columns: 7, itemsText: 'device:lampe=Lampe' },
    'tuiles_3',
  );
  assert.equal(badColumns.widget, null);
  assert.ok(badColumns.errors.columns);
});

test('bouton : icône conservée ; validation : révision et identifiants imbriqués', () => {
  const button = palette.buildWidget(
    'button_action',
    {
      label: 'Lampe',
      icon: 'lightbulb',
      targetKind: 'device',
      targetId: 'lampe-1',
      targetAction: '',
      requiresConfirmation: false,
      size: 'large',
      color: '',
    },
    'bouton_1',
  );
  assert.equal(button.widget.icon, 'lightbulb');
  assert.equal('action' in button.widget.target, false);
  assert.equal(palette.valuesFromWidget(button.widget).values.icon, 'lightbulb');

  const talk = palette.buildWidget('push_to_talk', { label: 'Parler' }, 'tuiles_1_item_1').widget;
  const group = palette.buildWidget(
    'tile_group',
    { title: '', columns: 2, itemsText: 'device:lampe=Lampe' },
    'tuiles_1',
  ).widget;
  const draft = {
    layoutId: 'layout_x',
    name: 'Écran',
    description: '',
    device: 'any',
    role: '',
    mode: '',
    isDefault: false,
    widgets: [talk, group],
  };
  const withoutRevision = layoutApi.validateLayoutDraft(draft);
  assert.equal(withoutRevision.ok, false);
  assert.ok(withoutRevision.errors.revision);
  const withRevision = layoutApi.validateLayoutDraft({ ...draft, revision: 2 });
  assert.equal(withRevision.ok, false);
  assert.ok(withRevision.errors['widgets[1].items[0].id']);
});

test('dupliquer un écran au nom long reste valide et un double clic ne crée qu’une copie', async () => {
  const longName = 'A'.repeat(80);
  const existing = {
    layoutId: 'layout_long',
    name: longName,
    description: '',
    device: 'any',
    role: '',
    mode: '',
    revision: 1,
    widgets: [],
    isDefault: false,
  };
  const api = createFakeApi([existing]);
  const editor = editorModule.createLayoutEditor({ onClose: () => {}, api });
  const root = editor.element;
  await settle();

  const duplicate = byAttr(root, 'data-action', 'duplicate-layout')[0];
  duplicate.dispatch('click');
  duplicate.dispatch('click');
  await settle(20);
  assert.equal(api.calls.filter((call) => call.kind === 'duplicate').length, 1);
  const call = api.calls[0];
  assert.equal(call.name.length, 80);
  assert.ok(call.name.endsWith(' (copie)'));
  assert.equal(byClass(root, 'admin-layout-item').length, 2);
  assert.match(byClass(root, 'admin-status')[0].textContent, /dupliqué/);

  // Suppression confirmée : la ligne disparaît sans recharger la liste.
  const remove = byAttr(root, 'data-action', 'delete-layout')[0];
  remove.dispatch('click');
  const confirm = byAttr(root, 'data-action', 'confirm-delete')[0];
  confirm.dispatch('click');
  confirm.dispatch('click');
  await settle(20);
  assert.equal(api.calls.filter((call2) => call2.kind === 'remove').length, 1);
  assert.equal(byClass(root, 'admin-layout-item').length, 1);
  assert.match(byClass(root, 'admin-status')[0].textContent, /supprimé/);

  editor.destroy();
});

test('écran existant : rôle non retirable, mode effacé envoyé, nouvel écran garde tous les rôles', async () => {
  const existing = {
    layoutId: 'layout_nuit',
    name: 'Écran nuit',
    description: 'Écran de nuit',
    device: 'panel',
    role: 'pilotage',
    mode: 'nuit',
    revision: 5,
    widgets: [],
    isDefault: false,
  };
  const api = createFakeApi([existing]);
  const editor = editorModule.createLayoutEditor({ onClose: () => {}, api });
  const root = editor.element;
  await settle();

  // Nouvel écran : « Tous les rôles » reste disponible.
  byAttr(root, 'data-action', 'new-layout')[0].dispatch('click');
  assert.equal(byAttr(root, 'data-layout-field', 'role')[0].children[0].disabled, false);

  byAttr(root, 'data-action', 'edit-layout')[0].dispatch('click');
  const roleSelect = byAttr(root, 'data-layout-field', 'role')[0];
  assert.equal(roleSelect.value, 'pilotage');
  assert.equal(roleSelect.children[0].disabled, true);

  const modeInput = byAttr(root, 'data-layout-field', 'mode')[0];
  modeInput.value = '';
  byAttr(root, 'data-action', 'save-layout')[0].dispatch('click');
  await settle(20);
  assert.equal(api.calls.length, 1);
  assert.equal(api.calls[0].kind, 'update');
  assert.equal(api.calls[0].payload.role, 'pilotage');
  assert.equal(api.calls[0].payload.mode, '');
  assert.equal(api.calls[0].payload.revision, 5);

  editor.destroy();
});

test('session expirée : l’éditeur prévient la couche principale', async () => {
  const api = createFakeApi();
  api.list = async () => {
    throw new authModule.SessionExpiredError('Jeton expiré.');
  };
  let notice = null;
  const editor = editorModule.createLayoutEditor({
    onClose: () => {},
    onSessionExpired: (message) => {
      notice = message;
    },
    api,
  });
  await settle();
  assert.equal(notice, 'Jeton expiré.');
  editor.destroy();
});

test('jetons : révocation confirmée, un appareil disparaît, l’appareil courant reste protégé', async () => {
  const tokens = [
    {
      tokenId: 'tok_admin',
      deviceName: 'Admin T-44',
      deviceType: 'desktop',
      role: 'administration',
      createdAt: '2026-12-23T10:00:00Z',
      enabled: true,
    },
    {
      tokenId: 'tok_device_a',
      deviceName: 'PC T-44',
      deviceType: 'desktop',
      role: 'lecture',
      createdAt: '2026-12-23T10:01:00Z',
      lastUsedAt: '2026-12-23T10:02:00Z',
      expiresAt: '2027-12-23T10:01:00Z',
      enabled: true,
    },
    {
      tokenId: 'tok_device_b',
      deviceName: 'Mobile T-44',
      deviceType: 'mobile',
      role: 'pilotage',
      createdAt: '2026-12-23T10:03:00Z',
      enabled: false,
    },
  ];
  const calls = [];
  const api = {
    async list(page, limit) {
      calls.push({ kind: 'list', page, limit });
      return { items: JSON.parse(JSON.stringify(tokens)), page, limit, total: tokens.length };
    },
    async revoke(tokenId) {
      calls.push({ kind: 'revoke', tokenId });
      const index = tokens.findIndex((token) => token.tokenId === tokenId);
      if (index >= 0) tokens.splice(index, 1);
    },
  };
  const view = tokensModule.createTokensView({
    onClose: () => {},
    api,
    currentTokenId: 'tok_admin',
  });
  const root = view.element;
  await settle();

  assert.equal(calls[0].kind, 'list');
  assert.equal(calls[0].page, 1);
  assert.equal(calls[0].limit, 25);
  assert.equal(byClass(root, 'admin-token-item').length, 3);
  assert.match(root.textContent, /PC T-44/);
  assert.match(root.textContent, /Mobile T-44/);

  const currentArticle = byAttr(root, 'data-token-id', 'tok_admin').find((node) =>
    (node.getAttribute('class') ?? '').includes('admin-token-item'),
  );
  const selfButton = byClass(currentArticle, 'btn')[0];
  assert.equal(selfButton.disabled, true);
  assert.match(selfButton.textContent, /Cet appareil/);

  const revokeButtons = byAttr(root, 'data-action', 'revoke-token');
  assert.equal(revokeButtons.length, 2);
  assert.equal(revokeButtons.some((button) => button.getAttribute('data-token-id') === 'tok_admin'), false);
  const revokeA = revokeButtons.find((button) => button.getAttribute('data-token-id') === 'tok_device_a');
  revokeA.dispatch('click');
  assert.equal(calls.filter((call) => call.kind === 'revoke').length, 0);
  assert.equal(byAttr(root, 'data-action', 'revoke-token').length, 1);

  const confirm = byAttr(root, 'data-action', 'confirm-revoke-token')[0];
  assert.equal(confirm.getAttribute('data-token-id'), 'tok_device_a');
  confirm.dispatch('click');
  confirm.dispatch('click');
  await settle(20);

  assert.equal(calls.filter((call) => call.kind === 'revoke').length, 1);
  assert.equal(calls.find((call) => call.kind === 'revoke').tokenId, 'tok_device_a');
  assert.equal(byClass(root, 'admin-token-item').length, 2);
  assert.doesNotMatch(byClass(root, 'admin-token-list')[0].textContent, /PC T-44/);
  assert.match(byClass(root, 'admin-status')[0].textContent, /révoqué/);
  assert.match(byClass(root, 'admin-status')[0].textContent, /refusé immédiatement/);
  assert.equal(byAttr(root, 'data-token-id', 'tok_device_a').length, 0);

  view.destroy();
});

test('jetons : pagination précédent et suivant', async () => {
  const calls = [];
  const api = {
    async list(page, limit) {
      calls.push({ kind: 'list', page, limit });
      return {
        items: [
          {
            tokenId: `tok_page_${page}`,
            deviceName: `Appareil ${page}`,
            deviceType: 'desktop',
            role: 'lecture',
            createdAt: '2026-12-23T10:00:00Z',
            enabled: true,
          },
        ],
        page,
        limit,
        total: 60,
        ...(page < 3 ? { nextPage: page + 1 } : {}),
      };
    },
    async revoke() {
      throw new Error('ne doit pas être appelé');
    },
  };
  const view = tokensModule.createTokensView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  assert.equal(byAttr(root, 'data-action', 'tokens-prev')[0].disabled, true);
  assert.equal(byAttr(root, 'data-action', 'tokens-next')[0].disabled, false);
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 3/);
  byAttr(root, 'data-action', 'tokens-next')[0].dispatch('click');
  await settle(20);
  assert.equal(calls.at(-1).page, 2);
  assert.match(root.textContent, /Appareil 2/);
  assert.equal(byAttr(root, 'data-action', 'tokens-prev')[0].disabled, false);
  byAttr(root, 'data-action', 'tokens-prev')[0].dispatch('click');
  await settle(20);
  assert.equal(calls.at(-1).page, 1);
  assert.equal(byClass(root, 'admin-token-item').length, 1);
  view.destroy();
});

test('journal d’audit : filtres, pagination et affichage des résultats', async () => {
  const entries = [
    {
      auditId: 'aud_ok',
      ts: '2026-12-23T10:05:00Z',
      tokenId: 'tok_device_a',
      deviceName: 'PC T-44',
      role: 'lecture',
      action: 'command.toggle',
      target: 'device:salon-lampe-01',
      result: 'ok',
      requestId: 'req_1',
    },
    {
      auditId: 'aud_failed',
      ts: '2026-12-23T10:06:00Z',
      tokenId: 'tok_device_b',
      deviceName: 'Mobile T-44',
      role: 'pilotage',
      action: 'token.revoke',
      target: 'token:tok_x',
      result: 'failed',
      errorCode: 'forbidden',
    },
  ];
  const calls = [];
  const api = {
    async list(query) {
      calls.push({ kind: 'list', query: JSON.parse(JSON.stringify(query)) });
      const page = query.page ?? 1;
      return {
        items: page === 1 ? entries : [{ ...entries[0], auditId: 'aud_page_2' }],
        page,
        limit: query.limit ?? 25,
        total: 60,
        ...(page < 3 ? { nextPage: page + 1 } : {}),
      };
    },
  };
  const view = auditModule.createAuditView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  assert.deepEqual(calls[0].query, { page: 1, limit: 25 });
  assert.equal(byClass(root, 'admin-audit-item').length, 2);
  assert.match(root.textContent, /command\.toggle/);
  assert.match(root.textContent, /Succès/);
  assert.match(root.textContent, /Échec/);
  assert.match(root.textContent, /forbidden/);
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 3/);
  assert.equal(byAttr(root, 'data-action', 'audit-prev')[0].disabled, true);
  assert.equal(byAttr(root, 'data-action', 'audit-next')[0].disabled, false);

  byAttr(root, 'data-audit-filter', 'tokenId')[0].value = ' tok_device_a ';
  byAttr(root, 'data-audit-filter', 'target')[0].value = 'device:salon-lampe-01';
  byAttr(root, 'data-audit-filter', 'result')[0].value = 'failed';
  byAttr(root, 'data-audit-filter', 'from')[0].value = '2026-12-23T10:00';
  byAttr(root, 'data-audit-filter', 'to')[0].value = '2026-12-23T11:00';
  byAttr(root, 'data-action', 'apply-audit-filters')[0].dispatch('click');
  await settle(20);

  const filtered = calls.at(-1).query;
  assert.equal(filtered.page, 1);
  assert.equal(filtered.limit, 25);
  assert.equal(filtered.tokenId, 'tok_device_a');
  assert.equal(filtered.target, 'device:salon-lampe-01');
  assert.equal(filtered.result, 'failed');
  assert.equal(Number.isNaN(new Date(filtered.from).getTime()), false);
  assert.equal(new Date(filtered.to).getTime() - new Date(filtered.from).getTime(), 3600000);

  byAttr(root, 'data-action', 'audit-next')[0].dispatch('click');
  await settle(20);
  const second = calls.at(-1).query;
  assert.equal(second.page, 2);
  assert.equal(second.tokenId, 'tok_device_a');
  assert.equal(second.result, 'failed');
  assert.match(root.textContent, /aud_page_2|command\.toggle/);
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 2 sur 3/);

  byAttr(root, 'data-action', 'audit-prev')[0].dispatch('click');
  await settle(20);
  assert.equal(calls.at(-1).query.page, 1);
  assert.equal(calls.at(-1).query.result, 'failed');

  byAttr(root, 'data-action', 'reset-audit-filters')[0].dispatch('click');
  await settle(20);
  assert.deepEqual(calls.at(-1).query, { page: 1, limit: 25 });
  assert.equal(byAttr(root, 'data-audit-filter', 'tokenId')[0].value, '');
  assert.equal(byAttr(root, 'data-audit-filter', 'result')[0].value, '');
  view.destroy();
});

test('journal d’audit : dates invalides ou inversées refusées avant l’appel API', async () => {
  const bad = auditModule.buildAuditQuery(
    { tokenId: '', target: '', result: '', from: 'pas-une-date', to: '' },
    1,
    25,
  );
  assert.equal(bad.errors.length, 1);
  const inverted = auditModule.buildAuditQuery(
    {
      tokenId: '',
      target: '',
      result: '',
      from: '2026-12-23T12:00',
      to: '2026-12-23T11:00',
    },
    1,
    25,
  );
  assert.equal(inverted.errors.length, 1);

  const calls = [];
  const api = {
    async list(query) {
      calls.push(query);
      return { items: [], page: 1, limit: 25, total: 0 };
    },
  };
  const view = auditModule.createAuditView({ onClose: () => {}, api });
  const root = view.element;
  await settle();
  assert.equal(calls.length, 1);
  byAttr(root, 'data-audit-filter', 'from')[0].value = 'n’importe quoi';
  byAttr(root, 'data-action', 'apply-audit-filters')[0].dispatch('click');
  await settle(20);
  assert.equal(calls.length, 1);
  assert.equal(byClass(root, 'admin-errors')[0].hidden, false);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Date de début invalide/);
  view.destroy();
});

test('jetons et audit : session expirée prévient la couche principale', async () => {
  const error = new authModule.SessionExpiredError('Jeton expiré.');
  const failing = {
    async list() {
      throw error;
    },
  };
  let noticeTokens = null;
  const tokensView = tokensModule.createTokensView({
    onClose: () => {},
    onSessionExpired: (message) => {
      noticeTokens = message;
    },
    api: { ...failing, async revoke() {} },
  });
  let noticeAudit = null;
  const auditView = auditModule.createAuditView({
    onClose: () => {},
    onSessionExpired: (message) => {
      noticeAudit = message;
    },
    api: failing,
  });
  await settle();
  assert.equal(noticeTokens, 'Jeton expiré.');
  assert.equal(noticeAudit, 'Jeton expiré.');
  tokensView.destroy();
  auditView.destroy();
});

test('jetons : échec de révocation, l’appareil reste et la confirmation se ferme', async () => {
  const token = {
    tokenId: 'tok_device_a',
    deviceName: 'PC T-44',
    deviceType: 'desktop',
    role: 'lecture',
    createdAt: '2026-12-23T10:00:00Z',
    enabled: true,
  };
  const api = {
    async list(page, limit) {
      return { items: [token], page, limit, total: 1 };
    },
    async revoke() {
      throw new Error('Échec serveur.');
    },
  };
  const view = tokensModule.createTokensView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  byAttr(root, 'data-action', 'revoke-token')[0].dispatch('click');
  byAttr(root, 'data-action', 'confirm-revoke-token')[0].dispatch('click');
  await settle(20);

  assert.equal(byClass(root, 'admin-token-item').length, 1);
  assert.equal(byAttr(root, 'data-action', 'confirm-revoke-token').length, 0);
  assert.equal(byAttr(root, 'data-action', 'revoke-token').length, 1);
  assert.equal(byClass(root, 'admin-errors')[0].hidden, false);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Échec serveur/);
  view.destroy();
});

test('jetons : révocation du dernier appareil d’une page revient à la page précédente', async () => {
  const tokens = Array.from({ length: 26 }, (_, index) => ({
    tokenId: `tok_${String(index + 1).padStart(2, '0')}`,
    deviceName: `Appareil ${index + 1}`,
    deviceType: 'desktop',
    role: 'lecture',
    createdAt: '2026-12-23T10:00:00Z',
    enabled: true,
  }));
  const revoked = [];
  const api = {
    async list(page, limit) {
      const start = (page - 1) * limit;
      return {
        items: JSON.parse(JSON.stringify(tokens.slice(start, start + limit))),
        page,
        limit,
        total: tokens.length,
        ...(start + limit < tokens.length ? { nextPage: page + 1 } : {}),
      };
    },
    async revoke(tokenId) {
      revoked.push(tokenId);
      const index = tokens.findIndex((token) => token.tokenId === tokenId);
      if (index >= 0) tokens.splice(index, 1);
    },
  };
  const view = tokensModule.createTokensView({ onClose: () => {}, api });
  const root = view.element;
  await settle();
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 2/);

  byAttr(root, 'data-action', 'tokens-next')[0].dispatch('click');
  await settle(20);
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 2 sur 2/);
  assert.match(root.textContent, /Appareil 26/);

  byAttr(root, 'data-action', 'revoke-token')[0].dispatch('click');
  byAttr(root, 'data-action', 'confirm-revoke-token')[0].dispatch('click');
  await settle(30);

  assert.deepEqual(revoked, ['tok_26']);
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 1 · 25 appareils/);
  assert.equal(byClass(root, 'admin-token-item').length, 25);
  assert.equal(byAttr(root, 'data-token-id', 'tok_26').length, 0);
  assert.match(byClass(root, 'admin-status')[0].textContent, /révoqué/);
  view.destroy();
});

test('jetons : échec du chargement d’une page conserve la page affichée', async () => {
  const api = {
    async list(page, limit) {
      if (page === 2) throw new Error('Page indisponible.');
      return {
        items: [
          {
            tokenId: 'tok_page_1',
            deviceName: 'Appareil 1',
            deviceType: 'desktop',
            role: 'lecture',
            createdAt: '2026-12-23T10:00:00Z',
            enabled: true,
          },
        ],
        page,
        limit,
        total: 60,
        nextPage: 2,
      };
    },
    async revoke() {},
  };
  const view = tokensModule.createTokensView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  byAttr(root, 'data-action', 'tokens-next')[0].dispatch('click');
  await settle(20);

  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 3/);
  assert.match(root.textContent, /Appareil 1/);
  assert.equal(byAttr(root, 'data-action', 'tokens-prev')[0].disabled, true);
  assert.equal(byAttr(root, 'data-action', 'tokens-next')[0].disabled, false);
  assert.equal(byClass(root, 'admin-errors')[0].hidden, false);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Page indisponible/);
  view.destroy();
});

test('journal d’audit : échec d’un filtre restaure les filtres appliqués et la pagination', async () => {
  const queries = [];
  let fail = false;
  const entry = {
    auditId: 'aud_1',
    ts: '2026-12-23T10:05:00Z',
    tokenId: 'tok_device_a',
    deviceName: 'PC T-44',
    role: 'lecture',
    action: 'command.toggle',
    target: 'device:salon-lampe-01',
    result: 'ok',
  };
  const api = {
    async list(query) {
      queries.push({ ...query });
      if (fail) throw new Error('Journal indisponible.');
      const page = query.page ?? 1;
      return { items: [entry], page, limit: query.limit ?? 25, total: 60, nextPage: page + 1 };
    },
  };
  const view = auditModule.createAuditView({ onClose: () => {}, api });
  const root = view.element;
  await settle();
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 3/);

  fail = true;
  byAttr(root, 'data-audit-filter', 'tokenId')[0].value = 'tok_absent';
  byAttr(root, 'data-action', 'apply-audit-filters')[0].dispatch('click');
  await settle(20);

  assert.equal(queries.at(-1).tokenId, 'tok_absent');
  assert.equal(byAttr(root, 'data-audit-filter', 'tokenId')[0].value, '');
  assert.equal(byClass(root, 'admin-audit-item').length, 1);
  assert.match(byClass(root, 'admin-pagination-summary')[0].textContent, /Page 1 sur 3/);
  assert.equal(byAttr(root, 'data-action', 'audit-next')[0].disabled, false);
  assert.equal(byClass(root, 'admin-errors')[0].hidden, false);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Journal indisponible/);

  fail = false;
  byAttr(root, 'data-action', 'audit-next')[0].dispatch('click');
  await settle(20);
  assert.equal(queries.at(-1).page, 2);
  assert.equal('tokenId' in queries.at(-1), false);
  view.destroy();
});

test('journal d’audit : double clic sur Appliquer ne lance qu’une requête', async () => {
  let calls = 0;
  const api = {
    async list(query) {
      calls += 1;
      await settle(15);
      return { items: [], page: query.page ?? 1, limit: query.limit ?? 25, total: 0 };
    },
  };
  const view = auditModule.createAuditView({ onClose: () => {}, api });
  const root = view.element;
  await settle(30);
  assert.equal(calls, 1);

  byAttr(root, 'data-audit-filter', 'result')[0].value = 'failed';
  const apply = byAttr(root, 'data-action', 'apply-audit-filters')[0];
  apply.dispatch('click');
  apply.dispatch('click');
  await settle(40);
  assert.equal(calls, 2);
  view.destroy();
});

test('destruction pendant une requête : la réponse n’est pas rendue', async () => {
  let resolveList;
  const pending = new Promise((resolve) => {
    resolveList = resolve;
  });
  const api = {
    async list() {
      return pending;
    },
    async revoke() {},
  };
  const view = tokensModule.createTokensView({ onClose: () => {}, api });
  view.destroy();
  resolveList({
    items: [
      {
        tokenId: 'tok_late',
        deviceName: 'Appareil tardif',
        deviceType: 'desktop',
        role: 'lecture',
        createdAt: '2026-12-23T10:00:00Z',
        enabled: true,
      },
    ],
    page: 1,
    limit: 25,
    total: 1,
  });
  await settle(10);
  assert.equal(byClass(view.element, 'admin-token-item').length, 0);
});
function createFakeGroupsApi(initial = []) {
  const groups = initial.map((group) => JSON.parse(JSON.stringify(group)));
  const calls = [];
  let counter = 1;
  return {
    calls,
    groups,
    async list() {
      return JSON.parse(JSON.stringify(groups));
    },
    async create(payload) {
      calls.push({ kind: 'create', payload: JSON.parse(JSON.stringify(payload)) });
      const group = { groupId: `grp_${counter++}`, ...payload };
      groups.push(group);
      return JSON.parse(JSON.stringify(group));
    },
    async update(groupId, payload) {
      calls.push({ kind: 'update', groupId, payload: JSON.parse(JSON.stringify(payload)) });
      const index = groups.findIndex((group) => group.groupId === groupId);
      if (index < 0) throw new Error('introuvable');
      groups[index] = { ...groups[index], ...payload };
      return JSON.parse(JSON.stringify(groups[index]));
    },
    async remove(groupId) {
      calls.push({ kind: 'remove', groupId });
      const index = groups.findIndex((group) => group.groupId === groupId);
      if (index >= 0) groups.splice(index, 1);
    },
    async run(groupId, options = {}) {
      calls.push({ kind: 'run', groupId, confirm: options.confirm === true });
      return { commandId: `cmd_grp_${counter++}`, status: 'pending' };
    },
  };
}

test('groupes : création de 4 appareils, exécution puis suppression', async () => {
  const api = createFakeGroupsApi();
  const view = groupsModule.createGroupsView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  byAttr(root, 'data-action', 'new-group')[0].dispatch('click');
  byAttr(root, 'data-group-field', 'name')[0].value = 'Lumières salon';
  byAttr(root, 'data-group-field', 'description')[0].value = 'Allume le salon';
  assert.equal(byAttr(root, 'data-group-field', 'itemDevice').length, 1);
  for (let index = 0; index < 3; index += 1) {
    byAttr(root, 'data-action', 'add-group-item')[0].dispatch('click');
  }
  const deviceInputs = byAttr(root, 'data-group-field', 'itemDevice');
  const actionInputs = byAttr(root, 'data-group-field', 'itemAction');
  assert.equal(deviceInputs.length, 4);
  const devices = ['salon-lampe-01', 'salon-lampe-02', 'cuisine-prise-01', 'entree-capteur-01'];
  const actions = ['on', 'on', 'on', 'read'];
  devices.forEach((deviceId, index) => {
    deviceInputs[index].value = deviceId;
    actionInputs[index].value = actions[index];
  });
  byAttr(root, 'data-action', 'save-group')[0].dispatch('click');
  await settle(20);

  const created = api.calls.find((call) => call.kind === 'create');
  assert.equal(created.payload.name, 'Lumières salon');
  assert.equal(created.payload.description, 'Allume le salon');
  assert.equal(created.payload.requiresConfirmation, false);
  assert.deepEqual(created.payload.items, [
    { deviceId: 'salon-lampe-01', action: 'on' },
    { deviceId: 'salon-lampe-02', action: 'on' },
    { deviceId: 'cuisine-prise-01', action: 'on' },
    { deviceId: 'entree-capteur-01', action: 'read' },
  ]);
  assert.equal(byAttr(root, 'data-group-id', 'grp_1').length > 0, true);
  assert.match(root.textContent, /4 appareils/);

  byAttr(root, 'data-action', 'run-group')[0].dispatch('click');
  await settle(20);
  const run = api.calls.find((call) => call.kind === 'run');
  assert.equal(run.groupId, 'grp_1');
  assert.equal(run.confirm, false);
  assert.match(byClass(root, 'admin-status')[0].textContent, /cmd_grp_/);

  byAttr(root, 'data-action', 'delete-group')[0].dispatch('click');
  assert.equal(api.calls.filter((call) => call.kind === 'remove').length, 0);
  byAttr(root, 'data-action', 'confirm-delete-group')[0].dispatch('click');
  await settle(20);
  assert.equal(api.calls.filter((call) => call.kind === 'remove').length, 1);
  assert.equal(byClass(root, 'admin-layout-item').length, 0);
  assert.match(byClass(root, 'admin-status')[0].textContent, /supprimé/);
  view.destroy();
});

test('groupes : confirmation obligatoire et modification', async () => {
  const api = createFakeGroupsApi([
    {
      groupId: 'grp_risque',
      name: 'Sécurité',
      requiresConfirmation: true,
      items: [{ deviceId: 'entree-serrure-01', action: 'lock' }],
    },
  ]);
  const view = groupsModule.createGroupsView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  byAttr(root, 'data-action', 'run-group')[0].dispatch('click');
  assert.equal(api.calls.filter((call) => call.kind === 'run').length, 0);
  byAttr(root, 'data-action', 'confirm-run-group')[0].dispatch('click');
  await settle(20);
  assert.equal(api.calls.find((call) => call.kind === 'run').confirm, true);

  byAttr(root, 'data-action', 'edit-group')[0].dispatch('click');
  assert.equal(byAttr(root, 'data-group-field', 'name')[0].value, 'Sécurité');
  assert.equal(byAttr(root, 'data-group-field', 'requiresConfirmation')[0].checked, true);
  byAttr(root, 'data-group-field', 'name')[0].value = 'Sécurité renforcée';
  byAttr(root, 'data-action', 'save-group')[0].dispatch('click');
  await settle(20);
  const updated = api.calls.find((call) => call.kind === 'update');
  assert.equal(updated.groupId, 'grp_risque');
  assert.equal(updated.payload.name, 'Sécurité renforcée');
  assert.equal(updated.payload.requiresConfirmation, true);
  view.destroy();
});

test('groupes : validation avant appel API et erreur serveur affichée', async () => {
  const api = createFakeGroupsApi();
  const view = groupsModule.createGroupsView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  byAttr(root, 'data-action', 'new-group')[0].dispatch('click');
  byAttr(root, 'data-action', 'save-group')[0].dispatch('click');
  await settle(10);
  assert.equal(api.calls.length, 0);
  assert.equal(byClass(root, 'admin-errors')[0].hidden, false);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /nom du groupe est obligatoire/);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Appareil 1 : identifiant requis/);

  byAttr(root, 'data-group-field', 'name')[0].value = 'Test';
  byAttr(root, 'data-group-field', 'itemDevice')[0].value = 'salon-lampe-01';
  byAttr(root, 'data-group-field', 'itemAction')[0].value = 'on';
  api.create = async () => {
    const { ApiError } = await vite.ssrLoadModule('/src/api/http.ts');
    throw new ApiError({
      status: 422,
      code: 'validation_failed',
      message: 'Requête invalide.',
      details: { items: 'Tableau de 1 à 50 éléments attendu' },
    });
  };
  byAttr(root, 'data-action', 'save-group')[0].dispatch('click');
  await settle(20);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Requête invalide/);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /Tableau de 1 à 50/);
  view.destroy();
});

function createFakeMacrosApi(initial = []) {
  const macros = initial.map((macro) => JSON.parse(JSON.stringify(macro)));
  const calls = [];
  let counter = 1;
  return {
    calls,
    macros,
    async list() {
      return JSON.parse(JSON.stringify(macros));
    },
    async create(payload) {
      calls.push({ kind: 'create', payload: JSON.parse(JSON.stringify(payload)) });
      const macro = { macroId: `mac_${counter++}`, ...payload };
      macros.push(macro);
      return JSON.parse(JSON.stringify(macro));
    },
    async update(macroId, payload) {
      calls.push({ kind: 'update', macroId, payload: JSON.parse(JSON.stringify(payload)) });
      const index = macros.findIndex((macro) => macro.macroId === macroId);
      if (index < 0) throw new Error('introuvable');
      macros[index] = { ...macros[index], ...payload };
      return JSON.parse(JSON.stringify(macros[index]));
    },
    async remove(macroId) {
      calls.push({ kind: 'remove', macroId });
      const index = macros.findIndex((macro) => macro.macroId === macroId);
      if (index >= 0) macros.splice(index, 1);
    },
    async run(macroId, options = {}) {
      calls.push({ kind: 'run', macroId, confirm: options.confirm === true });
      return { commandId: `cmd_mac_${counter++}`, status: 'pending' };
    },
  };
}

test('macros : création avec délai, exécution confirmée puis suppression', async () => {
  const api = createFakeMacrosApi();
  const view = macrosModule.createMacrosView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  byAttr(root, 'data-action', 'new-macro')[0].dispatch('click');
  byAttr(root, 'data-macro-field', 'name')[0].value = 'Nuit';
  byAttr(root, 'data-action', 'add-macro-step')[0].dispatch('click');
  const targets = byAttr(root, 'data-macro-field', 'stepTarget');
  const actions = byAttr(root, 'data-macro-field', 'stepAction');
  const delays = byAttr(root, 'data-macro-field', 'stepDelay');
  assert.equal(targets.length, 2);
  targets[0].value = 'salon-lampe-01';
  actions[0].value = 'off';
  delays[0].value = '0';
  targets[1].value = 'entree-serrure-01';
  actions[1].value = 'lock';
  delays[1].value = '2000';
  byAttr(root, 'data-macro-field', 'requiresConfirmation')[0].checked = true;
  byAttr(root, 'data-action', 'save-macro')[0].dispatch('click');
  await settle(20);

  const created = api.calls.find((call) => call.kind === 'create');
  assert.equal(created.payload.name, 'Nuit');
  assert.equal(created.payload.requiresConfirmation, true);
  assert.equal(created.payload.stopOnError, true);
  assert.deepEqual(created.payload.steps, [
    { deviceId: 'salon-lampe-01', action: 'off', delayMs: 0, waitForCompletion: true },
    { deviceId: 'entree-serrure-01', action: 'lock', delayMs: 2000, waitForCompletion: true },
  ]);
  assert.match(root.textContent, /2 étapes/);
  assert.match(root.textContent, /Confirmation requise/);

  byAttr(root, 'data-action', 'run-macro')[0].dispatch('click');
  assert.equal(api.calls.filter((call) => call.kind === 'run').length, 0);
  byAttr(root, 'data-action', 'confirm-run-macro')[0].dispatch('click');
  await settle(20);
  const run = api.calls.find((call) => call.kind === 'run');
  assert.equal(run.macroId, 'mac_1');
  assert.equal(run.confirm, true);
  assert.match(byClass(root, 'admin-status')[0].textContent, /cmd_mac_/);

  byAttr(root, 'data-action', 'delete-macro')[0].dispatch('click');
  byAttr(root, 'data-action', 'confirm-delete-macro')[0].dispatch('click');
  await settle(20);
  assert.equal(api.calls.filter((call) => call.kind === 'remove').length, 1);
  assert.equal(byClass(root, 'admin-layout-item').length, 0);
  view.destroy();
});

test('macros : étapes groupe et scène, validation du délai et modification', async () => {
  const api = createFakeMacrosApi([
    {
      macroId: 'mac_existante',
      name: 'Soirée',
      requiresConfirmation: false,
      stopOnError: false,
      steps: [
        { groupId: 'grp_lumieres_salon', delayMs: 0, waitForCompletion: true },
        { sceneId: 'scene-soir', delayMs: 500, waitForCompletion: false },
      ],
    },
  ]);
  const view = macrosModule.createMacrosView({ onClose: () => {}, api });
  const root = view.element;
  await settle();

  assert.match(root.textContent, /Continue sur erreur/);
  byAttr(root, 'data-action', 'edit-macro')[0].dispatch('click');
  const kinds = byAttr(root, 'data-macro-field', 'stepKind');
  const targets = byAttr(root, 'data-macro-field', 'stepTarget');
  assert.equal(kinds.length, 2);
  assert.equal(kinds[0].value, 'group');
  assert.equal(targets[0].value, 'grp_lumieres_salon');
  assert.equal(kinds[1].value, 'scene');
  assert.equal(byAttr(root, 'data-macro-field', 'stepDelay')[1].value, '500');
  assert.equal(byAttr(root, 'data-macro-field', 'stepWait')[1].checked, false);

  byAttr(root, 'data-macro-field', 'stepDelay')[0].value = '1.5';
  byAttr(root, 'data-action', 'save-macro')[0].dispatch('click');
  await settle(10);
  assert.equal(api.calls.filter((call) => call.kind === 'update').length, 0);
  assert.match(byClass(root, 'admin-errors')[0].textContent, /délai entier entre 0 et 3600000/);

  byAttr(root, 'data-macro-field', 'stepDelay')[0].value = '250';
  byAttr(root, 'data-action', 'save-macro')[0].dispatch('click');
  await settle(20);
  const updated = api.calls.find((call) => call.kind === 'update');
  assert.equal(updated.macroId, 'mac_existante');
  assert.deepEqual(updated.payload.steps, [
    { groupId: 'grp_lumieres_salon', delayMs: 250, waitForCompletion: true },
    { sceneId: 'scene-soir', delayMs: 500, waitForCompletion: false },
  ]);
  view.destroy();
});

test('groupes et macros : session expirée prévient la couche principale', async () => {
  const error = new authModule.SessionExpiredError('Jeton expiré.');
  const failing = {
    async list() {
      throw error;
    },
  };
  let noticeGroups = null;
  const groupsView = groupsModule.createGroupsView({
    onClose: () => {},
    onSessionExpired: (message) => {
      noticeGroups = message;
    },
    api: { ...failing, async create() {}, async update() {}, async remove() {}, async run() {} },
  });
  let noticeMacros = null;
  const macrosView = macrosModule.createMacrosView({
    onClose: () => {},
    onSessionExpired: (message) => {
      noticeMacros = message;
    },
    api: { ...failing, async create() {}, async update() {}, async remove() {}, async run() {} },
  });
  await settle();
  assert.equal(noticeGroups, 'Jeton expiré.');
  assert.equal(noticeMacros, 'Jeton expiré.');
  groupsView.destroy();
  macrosView.destroy();
});
