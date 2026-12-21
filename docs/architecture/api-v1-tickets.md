# Découpage en tickets — API de pilotage EXO v1 et interface web

Ce document découpe le plan en 50 tickets ordonnés. Chaque ticket donne un
objectif, les fichiers concernés et un critère de vérification.

Règles communes :

- Les chemins marqués **nouveau** sont des propositions à créer. Les autres
  fichiers existent déjà dans `D:/EXO/`.
- Un ticket ne modifie aucun fichier en travail en cours (audio TTS/XTTS,
  voix, réglages, caméras, services XTTS, scripts de lancement, etc.).
- Le contrat de référence est `docs/architecture/api-v1-openapi.yaml` et
  `docs/architecture/api-v1-websocket.md`. Le plan consolidé est
  `docs/architecture/api-v1-plan.md`.
- Les identifiants `SA-xx`, `JT-xx`, etc. renvoient au cahier de tests
  `docs/architecture/api-v1-tests.md`.
- Un ticket est terminé quand son critère de vérification est prouvé
  (test vert, capture, ou journal).
- HAL9000 est sous Windows 11. Les services sont des tâches du Planificateur
  de tâches (`*.task.xml`), pas des unités systemd.
- Un seul processus EXO porte le cœur et l'API (module `app/api/`).

## Vue d'ensemble

| Étape | Tickets | Nombre |
|---|---|---|
| 0. Préparation HAL9000 | T-01 à T-03 | 3 |
| 1. Socle API (santé, jetons, rôles) | T-04 à T-12 | 9 |
| 2. État et WebSocket | T-13 à T-18 | 6 |
| 3. Actions complètes | T-19 à T-27 | 9 |
| 4. Vidéo | T-28 à T-31 | 4 |
| 5. Voix sur Pi | T-32 à T-35 | 4 |
| 6. Écrans configurables et interface web | T-36 à T-46 | 11 |
| 7. Kiosque Pi et accès distant | T-47 à T-50 | 4 |

## Étape 0 — Préparation HAL9000

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-01 | Documenter HAL9000 : OS, Qt 6.9 et modules QtHttpServer/QtWebSockets, ports libres, disques, carte vidéo, réseau. | `docs/architecture/api-hal9000.md` (nouveau) ; `docs/index.md` | Fiche complète validée par lecture. Les ports prévus sont confirmés libres. |
| T-02 | Créer le jeu de test : appareils simulés (lumière, prise, volet, thermostat, serrure, capteur, média), pannes simulées, caméras de test, configuration de test. | `tests/cpp/api/api_fakes.h`, `tests/cpp/api/api_fakes.cpp`, `tests/cpp/api/test_api_fakes.cpp`, `config/api/api.test.json` (nouveaux) ; `tests/cpp/CMakeLists.txt` | Le binaire `test_api_fakes` expose au moins 12 appareils simulés, un appareil lent (8 s), un hors ligne, une caméra privée et une caméra hors ligne. La configuration de test utilise les ports 8652, 4443, 1994 et 8565. |
| T-03 | Figer des exemples de contrat HTTP et WebSocket pour les tests de contrat. | `tests/contracts/api-v1/http-*.json`, `tests/contracts/api-v1/websocket-*.json` (nouveaux) ; `tools/api/validate_contract.py` (nouveau) | Le script `python tools/api/validate_contract.py` valide le YAML OpenAPI et tous les exemples sans erreur. Il échoue si un champ obligatoire manque. Chaque opération HTTP et chaque événement du contrat WebSocket ont au moins un exemple. |

## Étape 1 — Socle API

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-04 | Créer le module API C++/Qt dans le processus EXO, avec démarrage après le cœur et arrêt propre. | `app/api/ApiModule.h`, `app/api/ApiModule.cpp` (nouveaux) ; `app/main.cpp` ; `CMakeLists.txt` | Compilation Release OK avec `Qt6::HttpServer` lié. `ApiModule` écoute sur `127.0.0.1:8642` sans route, démarre quand le cœur est prêt (`allServicesReady` ou `criticalServicesReady`) et s'arrête dans `aboutToQuit` avant l'arrêt des services. `start()` et `stop()` sont sans effet s'ils sont répétés ; un port occupé ne bloque pas EXO. Cycle de vie, port occupé et redémarrage prouvés dans `test_api_health`. |
| T-05 | Charger la configuration API (port local 8642, chemins, limites) et stocker les fichiers JSON de façon atomique. | `app/api/ApiConfig.h/.cpp`, `app/api/JsonFileStore.h/.cpp` (nouveaux) ; `app/api/ApiModule.h/.cpp`, `CMakeLists.txt` ; `config/api/api.json` (nouveau) | Configuration relue à chaque démarrage de l'API (`config/api/api.json`, ou `EXO_API_CONFIG` pour le profil de test). `JsonFileStore` écrit dans un fichier temporaire puis remplace le fichier cible de façon atomique (`QSaveFile`, sans écriture directe) : un échec d'écriture laisse l'ancien JSON intact. Relecture, validation, profil `EXO_API_CONFIG` et échec d'écriture prouvés dans `test_api_health`. |
| T-06 | Exposer `GET /health/live`, `GET /health/ready`, `GET /api/v1/info`, `GET /api/v1/status` et l'adaptateur d'état des sous-systèmes. | `app/api/HealthController.h/.cpp`, `app/api/HealthAdapter.h/.cpp` (nouveaux) ; `app/api/ApiModule.h/.cpp`, `app/main.cpp`, `CMakeLists.txt` ; `tests/cpp/api/test_api_health.cpp` (nouveau) | Tests `SA-01` à `SA-05` et `SA-07` verts (`test_api_health`). `HealthAdapter` lit `ServiceRegistry` (services supervisés) et sonde les ports locaux des services externes (domotique 8784/8785, réseau 8790, caméras 8786). Arrêter un sous-système met `ready` à `false`. Les routes `/health/*` sont publiques et sans secret. `/api/v1/info` et `/api/v1/status` exigent un `Authorizer` de rôle `lecture` ; sans `Authorizer`, elles répondent `401 unauthorized` (le branchement des jetons réels est fait en T-08). |
| T-07 | Gérer les jetons d'appareil : génération aléatoire, empreinte SHA-256, rôles, expiration, révocation, limitation des échecs d'appairage. | `app/api/TokenStore.h/.cpp`, `app/api/PairingService.h/.cpp`, `app/api/RateLimiter.h/.cpp` (nouveaux) | Tests `JT-01` à `JT-07` et `JT-14` verts (`test_api_tokens`). `TokenStore` génère un jeton opaque de 256 bits (`exo_` + base64url), ne stocke que l'empreinte SHA-256 dans `tokens.json`, applique la hiérarchie des rôles, l'expiration, la désactivation et la révocation. `PairingService` crée des codes à 6 chiffres valables 5 minutes, à usage unique ; `RateLimiter` bloque l'appairage après 5 échecs en 5 minutes (`429`, `retryAfterSeconds`). Les routes HTTP d'appairage et de gestion des jetons sont exposées en T-09 ; le contrôle commun des requêtes est ajouté en T-08. Aucun jeton en clair sur disque. |
| T-08 | Ajouter le contrôle commun des requêtes : jeton, rôle, `X-Request-Id`, `Idempotency-Key`, `X-Confirm`, format d'erreur unique, limites de taille et de débit. | `app/api/ApiAuth.h/.cpp`, `app/api/ApiErrors.h/.cpp`, `app/api/HttpRouter.h/.cpp` (nouveaux) | Tests `SC-02`, `SC-03` et `RL-04` verts. Chaque opération porte son rôle exigé. Corps > 1 Mo : `413 payload_too_large`. |
| T-09 | Exposer les routes d'appairage et de gestion des jetons : codes, appairage, liste, modification, révocation. | `app/api/TokenController.h/.cpp` (nouveau) | Tests `JT-01` à `JT-07`, `JT-10` (partie HTTP) et `JT-14` verts. La coupure WebSocket est vérifiée en T-14 (`JT-08` à `JT-10`). |
| T-10 | Tenir le journal d'audit : qui, quoi, cible, résultat, identifiant de requête. Rotation des fichiers. Aucun secret. | `app/api/AuditLog.h/.cpp` (nouveaux) ; `logs/audit/` (dossier d'exécution) | Une entrée est créée par action. Le test `SC-06` ne trouve aucun jeton, ticket ni mot de passe. |
| T-11 | Installer le service EXO comme tâche Windows (cœur + API), le proxy TLS local et la résolution de `exo.hal9000.local`. | `deploy/hal9000/exo-core.task.xml`, `deploy/hal9000/install-services.ps1`, `deploy/caddy/Caddyfile` (nouveaux) ; `docs/architecture/api-exploitation.md` (nouveau) | Après démarrage de la tâche EXO, `https://exo.hal9000.local/health/ready` répond. Le port 8642 n'écoute que sur `127.0.0.1`. La tâche revient seule après un arrêt forcé. Tests `SA-01` à `SA-07`, `SC-01` et `SC-02` verts. |
| T-12 | Écrire les tests d'intégration de l'étape 1. | `tests/cpp/test_api_socle.cpp` (nouveau) ; `tests/cpp/CMakeLists.txt` | Tous les cas de l'étape 1 du cahier (`api-v1-tests.md` §4) passent. |

## Étape 2 — État et WebSocket

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-13 | Créer le bus d'événements interne : sujets, enveloppe, compteur `seq` global, tampon de reprise de 5 minutes. | `app/api/EventBus.h/.cpp` (nouveaux) | Deux événements successifs ont des `seq` croissants. Le tampon renvoie les événements d'un `seq` donné dans l'ordre. |
| T-14 | Ouvrir le WebSocket d'état : tickets courts à usage unique, `hello`, snapshot, battement de cœur, limites, codes de fermeture. | `app/api/WsTicketStore.h/.cpp`, `app/api/WsHub.h/.cpp`, `app/api/TopicFilter.h/.cpp` (nouveaux) | Tests `WS-01` à `WS-05`, `WS-08` à `WS-12`, `WS-15` et `JT-08` à `JT-13` verts. Le 21e ticket renvoie `429 session_limit_reached`. |
| T-15 | Exposer pièces, appareils et scènes en lecture, et publier leurs événements. Lire l'état depuis les services existants sans les modifier. | `app/api/HouseAdapter.h/.cpp`, `app/api/HouseController.h/.cpp` (nouveaux) ; services domotique existants lus par WebSocket | `GET /rooms`, `GET /devices`, `GET /devices/{id}`, `GET /scenes` répondent. Un changement d'appareil simulé produit `state.changed` livré aux abonnés de `device:<id>` et de `house` (test `WS-03`). |
| T-16 | Exposer le plan 2D en lecture, la carte réseau et la liste des caméras, avec leurs événements. | `app/api/FloorplanAdapter.h/.cpp`, `app/api/FloorplanController.h/.cpp`, `app/api/NetworkController.h/.cpp`, `app/api/CameraController.h/.cpp` (nouveaux) ; `app/floorplan/FloorPlanController.*` lu sans modification | `GET /floorplan/{floor}`, `GET /network/map`, `GET /cameras` répondent. Une modification du plan produit `floorplan.updated`. |
| T-17 | Gérer la reprise avec `since`, le `resync.required`, la reconnexion et le retour à l'état sûr. | `app/api/WsHub.cpp`, `app/api/EventBus.cpp` | Tests `WS-06` et `WS-07` verts. Coupure de 10 s sans doublon ni perte. Le client ne redemande pas de snapshot après `resync.required`. |
| T-18 | Écrire les tests d'intégration WebSocket. | `tests/cpp/test_api_ws.cpp` (nouveau) ; `tests/cpp/CMakeLists.txt` | Tous les cas de l'étape 2 du cahier (`api-v1-tests.md` §4) passent. |

## Étape 3 — Actions complètes

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-19 | Construire le registre d'actions depuis les contrôleurs et les capacités des appareils, et exposer `GET /actions`. | `app/api/ActionRegistry.h/.cpp`, `app/api/ActionController.h/.cpp` (nouveaux) | Toute action visible dans EXO figure au catalogue. Chaque action a libellé, paramètres, risque et rôles (`RL-11`). |
| T-20 | Créer le gestionnaire de commandes : envoi à un appareil, délai, appareil occupé, appareil hors ligne, lots, événements `command.updated`. | `app/api/CommandManager.h/.cpp`, `app/api/CommandController.h/.cpp` (nouveaux) | Tests `CM-01` à `CM-08` et `WS-03` verts. Aucun succès affiché sans confirmation réelle (`CM-02`). Appareil occupé : `409 device_busy` ; hors ligne : `503 device_offline`. |
| T-21 | Ajouter l'idempotence des actions : conservation des clés par jeton pendant 24 h, même réponse au rejeu, conflit si le corps change. | `app/api/IdempotencyStore.h/.cpp` (nouveaux) ; `app/api/CommandController.cpp` | Tests `ID-01` à `ID-07` verts. Une même clé ne provoque jamais deux exécutions. |
| T-22 | Permettre le lancement des scènes, avec `X-Confirm: true` obligatoire pour les scènes à risque. | `app/api/SceneExecutor.h/.cpp` (nouveaux) ; `app/api/HouseController.cpp` | Tests `CM-09` et `CM-10`, `RL-12` et `RL-13` verts. Sans en-tête : `422 confirmation_required`. |
| T-23 | Gérer les groupes d'appareils : création, lecture, modification, suppression, exécution avec résultat par élément. | `app/api/GroupStore.h/.cpp`, `app/api/GroupExecutor.h/.cpp`, `app/api/GroupController.h/.cpp` (nouveaux) ; `config/api/groups.json` (nouveau) | Test `CM-11` vert. Un échec partiel donne `partial` avec détail. |
| T-24 | Gérer les macros : étapes ordonnées, délais, attente de fin, champ `stopOnError`, exécution. | `app/api/MacroStore.h/.cpp`, `app/api/MacroExecutor.h/.cpp`, `app/api/MacroController.h/.cpp` (nouveaux) ; `config/api/macros.json` (nouveau) | Tests `CM-12` et `CM-13` verts. L'ordre, les délais et l'arrêt sur échec sont respectés. |
| T-25 | Permettre les commandes du plan 2D : créer, modifier, supprimer un élément, appliquer une scène, contrôle de version. | `app/api/FloorplanCommandController.h/.cpp` (nouveau) ; `app/floorplan/FloorPlanItem.cpp` et `FloorPlanController.cpp` appelés par les actions existantes | Tests `CM-14` à `CM-16` verts. Toute modification passe par `POST /api/v1/floorplan/commands` avec `expectedVersion` ; une mauvaise version donne `409 version_conflict`. |
| T-26 | Exposer l'assistant en texte : question, réponse immédiate ou différée, `conversationId` dans la commande `202`, événements `assistant.*`. | `app/api/AssistantController.h/.cpp` (nouveaux) ; adaptateur vers l'orchestrateur existant | Test `CM-17` vert (`200`, ou `202` avec `conversationId` puis `assistant.final`). |
| T-27 | Brancher l'audit sur toutes les actions, vérifier le refus des requêtes forgées et écrire les tests de l'étape 3. | `app/api/CommandController.cpp`, `app/api/AuditLog.cpp` ; `tests/cpp/test_api_actions.cpp` (nouveau) ; `tests/cpp/CMakeLists.txt` | Tous les cas de l'étape 3 du cahier (`api-v1-tests.md` §4) passent, dont `CM-19` et `RL-14`. |

## Étape 4 — Vidéo

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-28 | Installer et configurer la passerelle vidéo locale sur HAL9000 (go2rtc) comme tâche Windows, sans modifier le service caméra existant. | `deploy/hal9000/go2rtc.yaml`, `deploy/hal9000/go2rtc.task.xml` (nouveaux) ; `app/api/MediaGatewayClient.h/.cpp` (nouveaux) | La tâche go2rtc démarre et le port UDP 8555 est confirmé. Un flux RTSP de test est lisible en WebRTC. Les identifiants caméra restent côté serveur. |
| T-29 | Gérer les sessions de flux : création, expiration à 60 s, fermeture, limites par appareil, caméras privées, accès administrateur, journalisation. | `app/api/StreamSessionManager.h/.cpp` (nouveaux) ; `app/api/CameraController.cpp` | Tests `VD-01` à `VD-03`, `VD-05` à `VD-10`, `VD-12`, `VD-13`, `RL-07`, `RL-08` verts. Limite : 2 sessions par caméra et par appareil (1 en kiosque), `429 stream_limit_reached`. |
| T-30 | Ajouter les événements caméra et la capture unique, puis les tests vidéo automatiques. | `app/api/CameraController.cpp`, `app/api/EventBus.cpp` ; `tests/cpp/test_api_video.cpp` (nouveau) ; `tests/cpp/CMakeLists.txt` | Tests `VD-01` à `VD-13` verts (VD-04 est manuel). La capture renvoie un JPEG valide. |
| T-31 | Afficher le flux dans l'interface : tuile caméra, lecture WebRTC, arrêt à la fermeture ou onglet caché. | `web/src/widgets/camera-tile.ts`, `web/src/media/player.ts` (nouveaux) | Test `VD-04` validé manuellement sur PC, smartphone et Pi. `VD-08`, `VD-09` OK. `VD-14` vérifié en T-47, `VD-15` en T-40. |

## Étape 5 — Voix sur Pi

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-32 | Créer les sessions micro : ouverture, état, arrêt, ticket court, contrôle `panel` et rôle `pilotage`. | `app/api/VoiceSessionManager.h/.cpp`, `app/api/VoiceController.h/.cpp` (nouveaux) | Tests `VX-01`, `VX-06`, `VX-07`, `RL-09`, `RL-10` verts. Une seule session active par platine (`409 conflict`). |
| T-33 | Recevoir le son par WebSocket binaire (paquets Opus bruts, 20 ms, 48 kHz, mono), gérer `voice.start`/`voice.stop`, coupure à 30 s, silence, envoi au STT, réponse texte et TTS, stockage court de l'audio et service `GET /voice/audio/{audioId}`. | `app/api/VoiceWsHandler.h/.cpp`, `app/api/SpeechBridge.h/.cpp`, `app/api/VoiceAudioStore.h/.cpp` (nouveaux) ; `app/api/VoiceController.cpp` | Tests `VX-02` à `VX-05`, `VX-08`, `VX-09`, `VX-11`, `VX-12` verts. Aucune trame acceptée avant `voice.start`. Fichier audio supprimé au plus 60 s après la fin de la session. |
| T-34 | Ajouter dans l'interface le bouton « Parler », la capture micro (Opus), le voyant actif et la lecture de la réponse vocale via `GET /voice/audio/{audioId}`. | `web/src/widgets/push-to-talk.ts`, `web/src/voice/mic.ts`, `web/src/voice/playback.ts` (nouveaux) | Sur le Pi, une phrase réelle est comprise et exécutée (`VX-10`). Le micro se coupe au relâchement. `VX-14`, `VX-15` OK. |
| T-35 | Écrire les tests automatiques de la voix. | `tests/cpp/test_api_voice.cpp` (nouveau) ; `tests/cpp/CMakeLists.txt` | Tous les cas de l'étape 5 du cahier (`api-v1-tests.md` §4) passent. Aucun fichier audio ne reste 60 s après la session (`VX-13`). |

## Étape 6 — Écrans configurables et interface web

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-36 | Stocker et valider les écrans : création, lecture, modification avec révision, suppression, duplication, écran par défaut protégé. | `app/api/LayoutStore.h/.cpp`, `app/api/LayoutValidator.h/.cpp`, `app/api/LayoutController.h/.cpp` (nouveaux) ; `config/api/layouts.json` (nouveau) | Tests `UI-01`, `UI-02`, `UI-04` à `UI-08` verts. Un widget de type inconnu est refusé à la création et à la modification (`422 validation_failed`). |
| T-37 | Résoudre l'écran à afficher selon l'appareil, le rôle et le mode, restreindre `layoutId` au rôle et à l'appareil, et pousser les modifications par `ui.layout`. | `app/api/LayoutController.cpp`, `app/api/EventBus.cpp` | Tests `UI-03`, `UI-09`, `UI-10` verts. Un client connecté reçoit le nouvel écran dès la modification. |
| T-38 | Créer le socle de la PWA : projet TypeScript/Vite, coque responsive, thème sombre, manifeste, service worker, mise à jour contrôlée. | `web/package.json`, `web/vite.config.ts`, `web/index.html`, `web/src/main.ts`, `web/public/manifest.webmanifest`, `web/src/service-worker.ts`, `web/src/styles/` (nouveaux) | `npm run build` passe. L'application s'installe sur smartphone et s'ouvre sur PC et Pi (`UI-21` vérifié). |
| T-39 | Écrire le client HTTP, l'écran d'appairage, le stockage protégé du jeton et la gestion des erreurs. | `web/src/api/http.ts`, `web/src/api/auth.ts`, `web/src/views/pairing.ts` (nouveaux) | Un nouvel appareil s'appaire avec un code (`JT-03`). Un jeton révoqué renvoie à l'écran d'appairage. |
| T-40 | Écrire le magasin d'état unique, le client WebSocket avec ticket, la reconnexion progressive, la reprise `since` et le mode hors ligne. | `web/src/api/ws.ts`, `web/src/store/state.ts`, `web/src/views/connection-banner.ts` (nouveaux) | Tests manuels `WS-13`, `WS-14` et `VD-15` OK. Aucun état périmé actif après 30 s sans liaison. |
| T-41 | Créer le rendu générique des widgets : bouton-action, interrupteur, curseur, sélecteur, bouton-scène, groupe de tuiles, et ignorer un widget inconnu avec un message. | `web/src/widgets/renderer.ts`, `web/src/widgets/button-action.ts`, `switch.ts`, `slider.ts`, `select.ts`, `scene-button.ts`, `tile-group.ts` (nouveaux) | Un écran de test s'affiche. Chaque widget envoie la bonne commande et attend l'événement. Curseur sans rafale (`UI-16`). Widget inconnu ignoré avec message (`UI-25`). |
| T-42 | Ajouter la navigation par plan, par presets de boutons et par listes avec filtres et recherche. | `web/src/widgets/plan.ts`, `web/src/widgets/list-filter.ts`, `web/src/views/plan-view.ts`, `web/src/store/filters.ts` (nouveaux) | Tests `UI-12` à `UI-14` OK. Les filtres se combinent. Un nouvel appareil apparaît sans modifier le code (`UI-23`). |
| T-43 | Créer l'éditeur d'écrans en mode administration dans la PWA. | `web/src/admin/layout-editor.ts`, `web/src/admin/widget-palette.ts`, `web/src/admin/layout-api.ts` (nouveaux) | Un administrateur crée « Platine entrée » avec boutons, plan, liste et bouton « Parler ». Elle s'affiche sur les trois clients (`UI-02`, `UI-03`). |
| T-44 | Ajouter l'administration des jetons et la consultation du journal d'audit. | `web/src/admin/tokens-view.ts`, `web/src/admin/audit-view.ts` (nouveaux) | Un appareil est révoqué depuis l'interface ; l'accès est refusé aussitôt. Le journal est paginé et filtrable. |
| T-45 | Ajouter l'édition simplifiée des groupes et des macros. | `web/src/admin/groups-view.ts`, `web/src/admin/macros-view.ts` (nouveaux) | Un groupe de 4 appareils est créé et exécuté. Une macro avec délai est créée et exécutée (`CM-11`, `CM-12`). |
| T-46 | Passer les tests d'interface : responsive, tactile, rôles, actions à risque, messages d'erreur. | `web/src/views/*.ts`, `web/src/widgets/*.ts` ; `docs/architecture/api-v1-tests.md` (résultats) | Tous les cas de l'étape 6 du cahier (`api-v1-tests.md` §4) passent, dont `UI-11` à `UI-17`, `UI-19`, `UI-21`, `UI-22`, `UI-24` sur smartphone, PC et Pi. |

## Étape 7 — Kiosque Pi et accès distant

| Ticket | Objectif | Fichiers concernés | Critère de vérification |
|---|---|---|---|
| T-47 | Préparer le Pi 5 en platine : installation du kiosque, Chromium plein écran, service `systemd` avec relance, écran toujours actif, diagnostic local. | `deploy/pi/install-kiosk.sh`, `deploy/pi/exo-kiosk.service`, `deploy/pi/check-kiosk.sh` (nouveaux) ; `docs/architecture/api-exploitation.md` | Après redémarrage électrique, l'interface de la platine s'affiche seule (`UI-27`). Une seule tuile vidéo active à la fois (`VD-14`). Un jeton platine révoqué bloque l'accès au prochain démarrage. |
| T-48 | Configurer l'accès distant : Tailscale sur HAL9000 et les clients, règles Caddy, trousseau d'appairage, vérification des ports. | `deploy/caddy/Caddyfile`, `deploy/hal9000/exo-core.task.xml`, `deploy/hal9000/install-services.ps1` ; `docs/architecture/api-acces-distant.md` (nouveau) | Accès complet depuis le réseau mobile. Aucun port redirigé sur la box (`SC-07`). HTTPS valide. |
| T-49 | Exécuter la campagne complète sur HAL9000 et le Pi : parcours santé, appairage, commande, vidéo, voix, écran, coupures réseau, mesures de latence. | `docs/architecture/api-v1-tests.md` (section résultats) ; jeux de test de `tests/contracts/api-v1/` | 100 % des cas `P0` OK. Aucun défaut ouvert de gravité haute ou critique. Latences mesurées et notées. |
| T-50 | Rédiger le guide d'exploitation et d'administration : sauvegarde, mise à jour, révocation, retour arrière, diagnostic. Mettre à jour l'index et le changelog. | `docs/architecture/api-exploitation.md` ; `docs/index.md` ; `CHANGELOG.md` | Un lecteur extérieur installe, sauvegarde et révoque un appareil avec le seul guide. Index et liens valides. |

## Ordre et dépendances

- Les tickets se suivent dans l'ordre des numéros. Deux tickets de la même
  étape peuvent avancer en parallèle s'ils ne partagent pas de fichier.
- Exemples de parallélisme possible : T-07 et T-10 ; T-23 et T-24 ;
  T-31 avec T-29 ; T-38 à T-42 avec T-28 à T-35.
- Un ticket qui touche un fichier partagé (`CMakeLists.txt`,
  `tests/cpp/CMakeLists.txt`, `app/api/ApiModule.*`, `EventBus.*`,
  `HttpRouter.*`) doit être fusionné avant le suivant qui le touche.
