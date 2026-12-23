# API EXO v1 — Contrat WebSocket

Ce document complète `docs/architecture/api-v1-openapi.yaml`. OpenAPI décrit
HTTP. Ce fichier décrit les événements en direct, la voix et les règles de
reprise.

## 1. Adresses

| Usage | Adresse | Jeton |
|---|---|---|
| État en direct | `wss://exo.hal9000.local/api/v1/ws?ticket=<ticket>` | Ticket court de `POST /api/v1/ws-tickets` (30 s) |
| Voix (platine) | `wss://exo.hal9000.local/api/v1/voice/ws?ticket=<ticket>` | Ticket court fourni par `POST /api/v1/voice/sessions` (60 s) |

Le ticket est à usage unique. Aucun jeton durable ne va dans une URL. Aucun
ticket ni jeton ne doit aller dans un journal.

Un ticket est lié au jeton et à son rôle. Une révocation, une désactivation
ou un changement de rôle du jeton coupe les sessions WebSocket ouvertes avec
le code de fermeture `4401`. Un changement de rôle s'applique tout de suite
aux requêtes HTTP.

Une session voix n'est ouverte que par le jeton qui l'a créée. Un autre jeton
reçoit la fermeture `4403`.

## 2. Cycle de vie de la session d'état

1. Le client demande un ticket : `POST /api/v1/ws-tickets`.
2. Le client ouvre le WebSocket avec ce ticket.
3. Le client envoie `hello`.
4. Le serveur envoie un `snapshot` des sujets demandés, avec son numéro de
   séquence.
5. Le serveur envoie les événements au fil de l'eau.
6. Le serveur envoie `ping` toutes les 15 s. Le client répond `pong`.
   Sans `pong` en 30 s, le serveur coupe la session.

### Message client `hello`

```json
{
  "type": "hello",
  "since": 1400,
  "topics": ["house", "device:salon-lampe-01", "status", "ui.layout"]
}
```

| Champ | Rôle |
|---|---|
| `since` | Dernier `seq` reçu (facultatif). Absent = snapshot complet seulement |
| `topics` | Filtres demandés. Absent ou vide = sujets autorisés par défaut : `house`, `status`, `commands`, `ui.layout` |
| `mode` | Mode actif demandé par la session (facultatif, 32 caractères maximum). Sert à résoudre `ui.layout` dans le snapshot et les événements. Absent = aucun mode |

Sujets possibles :

- `house` : appareils, pièces, scènes (état résumé)
- `device:<id>` : un appareil (état et changements d'état)
- `room:<id>` : une pièce
- `floorplan:<floor>` : un étage du plan
- `scenes`, `groups`, `macros`, `actions`
- `cameras`, `camera:<id>`
- `network`
- `commands` et `command:<id>`
- `assistant:<conversationId>`
- `ui.layout` : changement d'écran pour l'appareil
- `presence`, `modes`

La voix n'utilise pas le WebSocket d'état. Elle utilise le WebSocket voix du
§5.

### Message serveur `snapshot`

```json
{
  "type": "snapshot",
  "seq": 1420,
  "ts": "2026-12-21T08:00:00Z",
  "topics": ["house", "status", "ui.layout"],
  "data": {
    "house": { "devices": [], "rooms": [], "scenes": [] },
    "status": { "ready": true, "subsystems": [] },
    "ui.layout": {
      "layoutId": "platine-entree",
      "name": "Platine entree",
      "revision": 7,
      "widgets": [],
      "isDefault": true,
      "createdAt": "2026-12-21T08:00:00Z",
      "updatedAt": "2026-12-21T08:00:00Z"
    }
  }
}
```

Le snapshot de `ui.layout` contient le schéma `Layout` complet, comme
l'événement `ui.layout`.

Si `since` est fourni et que les événements manquants sont encore dans le
tampon (5 minutes), le serveur envoie les événements manquants dans l'ordre,
puis reprend le direct. Sinon, il envoie un snapshot complet, puis un
événement `resync.required`. Le client remplace son état par ce snapshot.
Il ne redemande pas un second snapshot.

### Messages client acceptés

| `type` | Contenu | Effet |
|---|---|---|
| `hello` | `since?`, `topics?` | Ouvre l'abonnement, envoie le `snapshot` |
| `subscribe` | `topics: string[]`, `since?` | Ajoute des sujets |
| `unsubscribe` | `topics: string[]` | Retire des sujets |
| `ping` | `id?` | Réponse `pong` |
| `pong` | — | Réponse au `ping` du serveur |

Après un `subscribe` sur `command:<id>`, le serveur envoie tout de suite la
commande dans son état courant, sous forme de `command.updated`. Le client ne
perd pas une commande rapide terminée avant son abonnement.

Les actions ne passent pas par ce WebSocket. Elles passent par HTTP.

## 3. Enveloppe d'événement

```json
{
  "seq": 1421,
  "ts": "2026-12-21T08:00:02Z",
  "topic": "device:salon-lampe-01",
  "type": "state.changed",
  "data": { "on": true, "level": 40, "quality": "confirmed", "online": true }
}
```

| Champ | Rôle |
|---|---|
| `seq` | Compteur global du cœur, croissant. Un trou = événement perdu → reconnexion avec `since` |
| `ts` | Date ISO 8601 UTC |
| `topic` | Sujet concerné |
| `type` | Type d'événement (voir §4) |
| `data` | Charge utile, propre au type |

Routage de `state.changed` : l'événement est livré aux abonnés de
`device:<id>` et à ceux de `house`. Le champ `topic` reste `device:<id>`.

## 4. Catalogue des événements

### Maison et appareils
| `type` | Sujet | `data` |
|---|---|---|
| `state.changed` | `device:<id>` et `house` | État modifié (`DeviceState`), `quality`, `online` |
| `device.updated` | `house` | `Device` sans son état complet (nom, pièce, capacités) |
| `device.added` | `house` | `Device` |
| `device.removed` | `house` | `{ "deviceId": "..." }` |
| `room.updated` | `house` | `Room` |
| `scene.updated` | `scenes` | `Scene` |
| `presence.changed` | `presence` | `{ "roomId": "...", "present": true }` |
| `mode.changed` | `modes` | `{ "mode": "nuit", "previous": "maison" }` |

### Commandes
| `type` | Sujet | `data` |
|---|---|---|
| `command.updated` | `command:<id>` et `commands` | `Command` (schéma OpenAPI) |

Le client envoie `subscribe` sur `command:<id>` juste après `202` pour suivre
une commande précise. Le sujet `commands` donne tous les changements.

### Actions, groupes, macros
| `type` | Sujet | `data` |
|---|---|---|
| `actions.updated` | `actions` | `{ "actionId": "...", "definition": ActionDefinition }` |
| `groups.updated` | `groups` | `Group` |
| `macros.updated` | `macros` | `Macro` |

### Plan 2D
| `type` | Sujet | `data` |
|---|---|---|
| `floorplan.updated` | `floorplan:<floor>` | `{ "floor": "...", "version": "...", "changedItemId": "..." }` |
| `floorplan.item.changed` | `floorplan:<floor>` | `{ "item": FloorplanItem }` |
| `floorplan.item.removed` | `floorplan:<floor>` | `{ "itemId": "..." }` |

### Réseau
| `type` | Sujet | `data` |
|---|---|---|
| `network.updated` | `network` | `{ "generatedAt": "...", "nodeCount": 23, "onlineCount": 19 }` |

### Caméras
| `type` | Sujet | `data` |
|---|---|---|
| `camera.state.changed` | `cameras` et `camera:<id>` | `{ "online": true, "private": false, "streamAvailable": true }` |
| `camera.session.ending` | `camera:<id>` | `{ "sessionId": "...", "expiresAt": "..." }` |

### Interface
| `type` | Sujet | `data` |
|---|---|---|
| `ui.layout` | `ui.layout` | `{ "layout": Layout }` pour l'appareil connecté |
| `ui.layouts.updated` | `ui.layout` | `{ "layoutId": "...", "revision": 8, "deleted": false }` |

Le serveur résout `ui.layout` selon l'appareil, le rôle et le mode de la
session. Un écran mis à jour provoque le rechargement de l'affichage. Un
événement `mode.changed` met à jour le mode de chaque session et pousse
`ui.layout` si l'écran résolu change. Si l'écran devient invalide, le
client revient à l'écran par défaut.

### Assistant
| `type` | Sujet | `data` |
|---|---|---|
| `assistant.started` | `assistant:<conversationId>` | `{ "commandId": "..." }` |
| `assistant.final` | `assistant:<conversationId>` | `AssistantAnswer` |
| `assistant.error` | `assistant:<conversationId>` | `ErrorDetail` |

### État du cœur
| `type` | Sujet | `data` |
|---|---|---|
| `status.changed` | `status` | `{ "ready": true, "subsystems": [SubsystemHealth] }` |
| `resync.required` | tous | `{ "reason": "gap_too_old" }` |

## 5. Session voix

1. `POST /api/v1/voice/sessions` (rôle `pilotage`, appareil de type `panel`).
2. La réponse donne `voiceSessionId`, `wsUrl` et `expiresIn`.
3. Le client ouvre le WebSocket voix avec le ticket.
4. L'utilisateur appuie sur « Parler ». Le client envoie `voice.start`.
5. Le client envoie le son en trames **binaires** : paquets Opus bruts,
   20 ms, 48 kHz, mono, un paquet par message. Pas de conteneur Ogg ou WebM.
6. À la fin de l'appui, le client envoie `voice.stop`. Le serveur coupe aussi
   si l'appui dure plus de 30 s.
7. Le serveur envoie `voice.started`, `voice.partial`, `voice.final`,
   `voice.reply`, `voice.audio`, puis `voice.ended`.
8. `DELETE /api/v1/voice/sessions/{id}` ou la fermeture du WebSocket libère
   le micro.

Messages texte client : `voice.start`, `voice.stop`, `voice.cancel`, `ping`.

Messages serveur : `pong`, puis les événements ci-dessous. Sur le WebSocket
voix, chaque message est un objet JSON `{ "ts", "type", "data" }`. Il n'y a
ni `seq` ni `topic`.

| `type` | `data` |
|---|---|
| `voice.started` | `{ "voiceSessionId": "...", "ts": "..." }` |
| `voice.partial` | `{ "text": "allume la lu..." }` |
| `voice.final` | `{ "text": "allume la lumière du salon" }` |
| `voice.reply` | `{ "text": "C'est fait.", "conversationId": "..." }` |
| `voice.audio` | `{ "audioId": "...", "url": "/api/v1/voice/audio/...", "expiresAt": "..." }` |
| `voice.ended` | `{ "reason": "released" }` |
| `voice.error` | `ErrorDetail` |

Valeurs de `voice.ended.reason` : `released` (relâchement), `max_duration`
(appui de plus de 30 s), `cancelled` (`voice.cancel` ou `DELETE`),
`no_speech` (silence ou aucune parole reconnue), `error`.

Une session sans parole ou annulée n'exécute aucune commande.

Réponse vocale : le client récupère le fichier avec
`GET /api/v1/voice/audio/{audioId}` et son jeton porteur, puis le lit. Le
serveur garde ce fichier au plus 60 secondes après la fin de la session, puis
le supprime. Aucun enregistrement n'est conservé par défaut.

Le serveur impose :

- aucune trame binaire sans `voice.start` ;
- taille maximale de 64 Ko par trame binaire ;
- rôle `pilotage` et type d'appareil `panel` ;
- une seule session voix active par platine (`409 conflict` pour la 2e) ;
- coupure si le relâchement n'arrive pas.

## 6. Reconnexion et mode hors ligne

- Le client se reconnecte avec un délai croissant et un peu de hasard :
  1 s, 2 s, 4 s, 8 s, 16 s, 30 s maximum.
- À chaque reconnexion : nouveau ticket, `hello` avec le dernier `seq`.
- Pendant la coupure : bandeau « Reconnexion en cours », état affiché en gris,
  commandes actives désactivées.
- Après 30 s sans liaison : message « Hors ligne ». Ne jamais garder un état
  périmé avec l'apparence d'un état valide.
- Un `resync.required` suit un snapshot complet. Le client remplace son état
  par ce snapshot et reprend les événements en direct. Il ne redemande pas
  un second snapshot.

## 7. Codes de fermeture

| Code | Sens | Action du client |
|---|---|---|
| `1000` | Fermeture normale | Ne pas reconnecter |
| `4401` | Jeton ou ticket invalide, expiré, révoqué ou changé de rôle | Réappairer ou redemander un ticket |
| `4403` | Rôle insuffisant ou session d'un autre appareil | Ne pas reconnecter, afficher l'erreur |
| `4408` | Battement de cœur dépassé | Reconnecter |
| `4429` | Trop de sessions ou de messages | Attendre puis reconnecter |
| `1011` | Erreur interne du serveur | Reconnecter avec délai |

## 8. Limites

WebSocket d'état :

- 20 sessions d'état simultanées. Au-delà, `POST /api/v1/ws-tickets` renvoie
  `429 session_limit_reached`.
- 20 tickets demandés par minute et par appareil. Au-delà, `429 rate_limited`.
- 200 événements par seconde et par client.
- Client trop lent (retard > 1000 événements) : coupure `4429`, le client
  reprend par snapshot.
- Message texte client maximal : 16 Ko. Message serveur maximal : 1 Mo.

WebSocket voix :

- trame binaire maximale : 64 Ko ;
- une session voix active par platine ;
- un seul WebSocket voix par session.
