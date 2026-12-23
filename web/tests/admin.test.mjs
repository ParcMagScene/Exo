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
