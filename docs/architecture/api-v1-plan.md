# Plan de l'API de pilotage EXO et de l'interface web (v1)

Ce document est le plan de référence consolidé. Il renvoie aux contrats :

- `docs/architecture/api-v1-openapi.yaml` : contrat HTTP.
- `docs/architecture/api-v1-websocket.md` : contrat WebSocket, voix et reprise.
- `docs/architecture/api-v1-tests.md` : cahier de tests et critères par étape.
- `docs/architecture/api-v1-tickets.md` : découpage en tickets T-01 à T-50.
- `docs/architecture/api-hal9000.md` : fiche machine HAL9000 (T-01).

## 1. Principes

- Le cœur EXO sur HAL9000 est la seule source de vérité. Les clients lisent
  l'état et envoient des commandes. Ils ne parlent jamais aux appareils.
- L'API n'écoute que sur `127.0.0.1`. Le proxy TLS local Caddy expose
  `https://exo.hal9000.local`.
- Une action qui modifie l'état crée une commande asynchrone : réponse `202`,
  puis événement `command.updated` et lecture de `GET /commands/{id}`.
- Le client n'affiche jamais un état supposé. Il attend la confirmation.
- Les pannes sont visibles : un client hors liaison n'affiche pas un état
  valide.
- L'accès local fonctionne sans Internet. L'accès distant (Tailscale) est une
  couche en plus.

## 2. Architecture et processus

- **Un seul processus EXO** sur HAL9000 : le cœur C++/Qt et le module API
  (`app/api/`) vivent dans le binaire `RaspberryAssistant`. Le module API
  démarre quand le cœur est prêt et s'arrête proprement.
- **Services séparés** : Caddy (proxy TLS local, port 443) et go2rtc
  (passerelle vidéo, ports 1984 et 8555).
- **HAL9000 est sous Windows 11.** Les services sont des tâches du
  Planificateur de tâches Windows, pas des unités systemd. Trois tâches :
  `EXO`, `Caddy`, `go2rtc`. Voir la fiche HAL9000.
- **Démarrage ordonné** : tâche `EXO` (réseau puis cœur et API), puis Caddy,
  puis go2rtc. Chaque tâche est relancée en cas d'échec. Aucun client n'est
  servi tant que `/health/ready` est faux.
- **Ports de production** : API `127.0.0.1:8642`, Caddy 443 et 80, go2rtc
  1984 et 8555 (8554 optionnel). Détail et état des ports dans la fiche
  HAL9000.
- **Ports de test** : API 8652, proxy 4443, go2rtc 1994 et 8565. Voir le
  cahier de tests §2.

## 3. Rôles, jetons et sécurité

- Rôles : `lecture`, `pilotage`, `administration`. La hiérarchie est
  `administration` ⊇ `pilotage` ⊇ `lecture`. Chaque opération HTTP porte
  `x-required-role`.
- Exception documentée : une caméra privée exige `administration` pour le
  flux et la capture, même si l'opération est de rôle `lecture`.
- Le jeton d'appareil est opaque (256 bits), remis une fois, stocké sous
  forme d'empreinte SHA-256. Le jeton en clair n'apparaît jamais dans un
  fichier ni dans un journal.
- Appairage par code à 6 chiffres, valable 5 minutes, à usage unique. 5
  échecs en 5 minutes bloquent l'appairage (`429`).
- Tickets WebSocket courts à usage unique : 30 s pour l'état, 60 s pour la
  voix. Un jeton durable ne va jamais dans une URL.
- Une révocation, une désactivation ou un changement de rôle de jeton coupe
  les sessions WebSocket ouvertes avec le code `4401`. Le changement de rôle
  s'applique tout de suite en HTTP.
- Une session (commande, flux, voix) n'est lisible et modifiable que par le
  jeton qui l'a créée. L'administration révoque un jeton pour tout couper.
- Actions à risque : l'en-tête `X-Confirm: true` est obligatoire pour une
  action de niveau `high`, ou pour une scène, un groupe ou une macro qui
  exige une confirmation. Sans en-tête : `422 confirmation_required`.
- Idempotence : `Idempotency-Key` est propre à chaque jeton. Une clé est
  gardée 24 heures. Un rejeu avec le même corps renvoie la même réponse. Un
  rejeu avec un autre corps donne `409 idempotency_conflict`.

## 4. Contrat HTTP et WebSocket

- Le contrat HTTP est `api-v1-openapi.yaml`. Il fixe les chemins, les
  schémas, les rôles, les codes d'erreur et leurs statuts.
- Le contrat WebSocket est `api-v1-websocket.md`. Il fixe les sujets, les
  événements, la reprise, la voix et les codes de fermeture.
- Codes d'erreur et statuts HTTP : voir le tableau dans
  `api-v1-openapi.yaml` (section `info.description`). Il n'y a qu'une règle
  par code.
- Toute validation renvoie `422 validation_failed`. Aucun `400` n'est utilisé.
- Le plan 2D se modifie uniquement par `POST /api/v1/floorplan/commands`
  avec `expectedVersion` : réponse `202`, puis événements `floorplan.*`.
  Toute version fausse donne `409 version_conflict`.
- L'assistant répond `200` (réponse immédiate) ou `202` avec une commande qui
  contient `conversationId`.
- Limites : corps HTTP 1 Mo (`413 payload_too_large`), 60 actions de
  pilotage par minute et par appareil (`429 rate_limited`), 5 échecs
  d'appairage en 5 minutes (`429`), 20 tickets WebSocket par minute et par
  appareil (`429 rate_limited`), 20 sessions d'état simultanées (`429
  session_limit_reached`).

## 5. Vidéo

- Passerelle locale go2rtc sur HAL9000. Les identifiants des caméras restent
  côté serveur. Le navigateur ne reçoit qu'une session courte.
- Session de flux : `POST /api/v1/cameras/{id}/stream`, réponse `201`,
  durée 60 s, protocole `webrtc` uniquement en v1. Le repli MSE ou HLS est
  hors périmètre v1.
- Limite : 2 sessions par caméra et par appareil ; 1 seule en mode kiosque
  (platine). Au-delà : `429 stream_limit_reached`.
- Caméra privée : rôle `administration` pour le flux et la capture.
- Caméra hors ligne : `503 device_offline`.
- Capture unique : `POST /api/v1/cameras/{id}/snapshot` (JPEG).
- Une tuile active à la fois en mode kiosque. Le flux est coupé quand
  l'onglet passe en arrière-plan ou quand la tuile se ferme.
- L'ouverture d'un flux est journalisée (cible `camera:<id>`, sans adresse
  de flux ni identifiant de session).

## 6. Voix sur la platine

- Appui pour parler (`push_to_talk`). Le rôle `pilotage` et un appareil de
  type `panel` sont obligatoires.
- Le navigateur capture le micro et encode en Opus. Il envoie des paquets
  Opus bruts (20 ms, 48 kHz, mono), un paquet par message binaire sur le
  WebSocket voix.
- Le relâchement ou l'arrêt coupe le micro. Coupure automatique après 30 s
  d'appui (`voice.ended`, raison `max_duration`). Un silence donne
  `voice.ended`, raison `no_speech`, sans commande.
- Les événements : `voice.started`, `voice.partial`, `voice.final`,
  `voice.reply`, `voice.audio`, `voice.ended`, `voice.error`.
- La réponse vocale est servie par `GET /api/v1/voice/audio/{audioId}` avec
  le jeton porteur. Le fichier est supprimé au plus 60 s après la fin de la
  session. Aucun enregistrement n'est conservé par défaut.
- Une seule session voix active par platine (`409 conflict`). Une session
  n'est accessible qu'au jeton qui l'a créée (`4403` sinon).

## 7. Écrans configurables et interface web

- Un écran est une disposition déclarative de widgets, stockée côté serveur
  (`config/api/layouts.json`). Même écran sur smartphone, PC et Pi, adapté à
  la taille.
- Widgets : `button_action`, `switch`, `slider`, `select`, `scene_button`,
  `list_filter`, `plan`, `tile_group`, `camera_tile`, `push_to_talk`.
  Un type inconnu est refusé à la création et à la modification (`422
  validation_failed`). À l'affichage, un widget inconnu est ignoré avec un
  message.
- Navigation : presets de boutons, plan 2D, listes avec filtres.
- Résolution de l'écran (`GET /ui/layout`) : écran qui correspond à
  l'appareil, au rôle et au mode ; sinon l'écran par défaut. Un `layoutId`
  n'est accepté que s'il correspond au rôle du jeton et au type d'appareil.
- L'éditeur d'écrans est dans la PWA, en mode administration (ticket T-43).
  Le mode kiosque verrouillé n'expose jamais l'édition.
- Le serveur applique toujours le rôle. Un bouton masqué reste refusé si
  l'appel est forgé.

## 8. Étapes

| Étape | Tickets | Livrable | Critère d'acceptation |
|---|---|---|---|
| 0. Préparation HAL9000 | T-01 à T-03 | Fiche machine, appareils simulés, exemples de contrat | Fiche validée ; binaire de test complet ; script de validation vert |
| 1. Socle API | T-04 à T-12 | Module API dans EXO, santé, jetons, rôles, audit, tâche Windows EXO, Caddy | Cas de l'étape 1 du cahier OK ; service relancé seul ; `/health/ready` répond via HTTPS |
| 2. État et WebSocket | T-13 à T-18 | Bus d'événements, WebSocket, reprise, maison, plan, réseau, caméras | Cas de l'étape 2 OK ; coupure de 10 s reprise sans perte ni doublon |
| 3. Actions complètes | T-19 à T-27 | Catalogue d'actions, commandes, idempotence, scènes, groupes, macros, plan, assistant | Cas de l'étape 3 OK ; jamais de succès sans confirmation ; plan modifié par commande versionnée |
| 4. Vidéo | T-28 à T-31 | go2rtc, sessions, captures, tuile vidéo | Cas de l'étape 4 OK ; flux WebRTC sur PC, smartphone et Pi ; caméra privée refusée en `lecture` |
| 5. Voix sur Pi | T-32 à T-35 | Sessions micro, WebSocket voix, audio de réponse, bouton « Parler » | Cas de l'étape 5 OK ; phrase réelle comprise et exécutée ; micro coupé au relâchement |
| 6. Écrans et interface web | T-36 à T-46 | Stockage des écrans, PWA, éditeur en administration, tests UI | Cas de l'étape 6 OK ; écran « Platine entrée » créé dans la PWA et affiché sur les 3 clients |
| 7. Kiosque Pi et accès distant | T-47 à T-50 | Kiosque Pi, Tailscale, guide d'exploitation | Cas de l'étape 7 OK ; redémarrage électrique sans intervention ; accès mobile sans port ouvert sur la box |

Le détail des tests par étape est dans `api-v1-tests.md` §4.

## 9. Décisions tranchées

| Sujet | Décision |
|---|---|
| Processus API | Module dans le processus EXO. Une tâche Windows `EXO` pour le cœur et l'API. |
| Services Windows | Planificateur de tâches (T-11). Pas de systemd. |
| Statut de validation | `422 validation_failed` uniquement. |
| Corps trop grand | `413 payload_too_large` (1 Mo). |
| Appareil occupé | `409 device_busy`. |
| Version périmée | `409 version_conflict`. |
| Appareil ou caméra hors ligne | `503 device_offline`. |
| Limite de flux | `429 stream_limit_reached`. |
| Limite de sessions d'état | `429 session_limit_reached` sur `POST /ws-tickets`. |
| Confirmation | En-tête `X-Confirm: true` seulement. Absence : `422 confirmation_required`. Le champ `confirmation` du corps est supprimé. |
| Changement de rôle d'un jeton | Appliqué tout de suite en HTTP ; sessions WebSocket coupées `4401`. |
| Idempotence | Clé par jeton, gardée 24 h. Rejeu identique : même réponse. Corps différent : `409 idempotency_conflict`. |
| Plan 2D | Modification uniquement par `POST /floorplan/commands` avec `expectedVersion` (`version` dans `Floorplan`). La route PATCH est supprimée. |
| Widget inconnu | Refusé à l'écriture (`422`) ; ignoré à l'affichage avec un message. |
| Voix, format | Paquets Opus bruts, 20 ms, 48 kHz, mono, un par message binaire (≤ 64 Ko). |
| Voix, silence | `voice.ended`, raison `no_speech`, aucune commande. |
| Voix, durée | `voice.ended`, raison `max_duration` à 30 s. |
| Voix, réponse | Fichier servi par `GET /voice/audio/{audioId}`, supprimé ≤ 60 s après la session. |
| Repli vidéo | WebRTC seulement en v1. MSE et HLS hors périmètre. |
| Macro | Étapes séquentielles. Champ `stopOnError` (défaut vrai). Pas de lancement simultané en v1. |
| Éditeur d'écrans | Dans la PWA en mode administration (T-43), pas dans EXO desktop. |
| Étape 0 | Aucun test d'API à l'étape 0. Le TLS et SC-07 sont vérifiés plus tard (étapes 1 et 7). |
