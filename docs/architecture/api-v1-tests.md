# Cahier de tests — API de pilotage EXO v1 et interface web

Ce cahier couvre le contrat `docs/architecture/api-v1-openapi.yaml` et le
contrat `docs/architecture/api-v1-websocket.md`. Il donne les cas de test,
puis les critères d'acceptation par étape du plan
(`docs/architecture/api-v1-plan.md`).

Aucun cas ne demande de modifier un appareil réel sans précaution. Les
appareils et les caméras sont simulés ou isolés en environnement de test.

## 1. Conventions

| Élément | Règle |
|---|---|
| Identifiant | `XX-NN`, par domaine |
| Priorité | `P0` bloquant, `P1` important, `P2` confort |
| Type | `Auto` = test automatisé, `Manuel` = vérification humaine |
| Résultat | `OK`, `KO`, `Non testé`, `Bloqué` |
| Preuve | Capture d'écran, journal, réponse HTTP, extrait WebSocket |

Domaines : `SA` santé, `JT` jetons et appairage, `RL` rôles, `WS` WebSocket
et reconnexion, `ID` idempotence, `CM` commandes, `VD` vidéo, `VX` voix,
`UI` écrans configurables et interface web, `SC` sécurité transverse.

## 2. Environnement de test

- **Hôte de test** : copie de HAL9000 ou HAL9000 avec un profil de test. Les
  ports de test sont : API `127.0.0.1:8652`, proxy `4443`, go2rtc `1994` et
  `8565`. Aucun appareil réel critique branché.
- **Configuration de test** : `config/api/api.test.json` (port 8652, chemins
  de test), choisi avec `EXO_API_CONFIG=D:/EXO/config/api/api.test.json`.
  Par défaut, l'API lit `config/api/api.json`. Aucun fichier de production
  n'est modifié.
- **Appareils simulés** : au moins 12 appareils simulés : lumière avec niveau
  et couleur, prise, volet, thermostat, serrure, capteur, média. Une panne
  simulée pour un appareil hors ligne. Un appareil lent (réponse en 8 s).
- **Caméras de test** : une caméra RTSP simulée publique, une caméra privée,
  une caméra hors ligne. Passerelle vidéo locale de test.
- **Clients** : navigateur de bureau, smartphone avec certificat local
  installé, Raspberry Pi 5 avec micro et écran tactile.
- **Jetons de test** : un par rôle et par type d'appareil, créés par
  appairage. Un jeton `panel` en rôle `pilotage`, un jeton `panel` en rôle
  `lecture`.
- **Outils** : client HTTP en ligne de commande, client WebSocket, outil de
  coupure réseau, navigateur de bureau piloté automatiquement (Playwright)
  pour les cas UI marqués `Auto`, horloge contrôlée si possible.
- **Remise à zéro** : entre deux séries, restaurer les écrans, groupes,
  macros, jetons et appareils simulés. Vérifier le journal d'audit.

## 3. Cas de test

### 3.1 Santé (`SA`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| SA-01 | P0 | Auto | `GET /health/live` sans jeton | `200`, `{"status":"ok"}`, aucun secret |
| SA-02 | P0 | Auto | `GET /health/ready` quand tous les sous-systèmes sont prêts | `200`, `ready:true`, chaque sous-système `ok` |
| SA-03 | P0 | Auto | Arrêter la domotique, puis `GET /health/ready` | `200`, `ready:false`, `domotique` en `down` ou `degraded` |
| SA-04 | P0 | Auto | `GET /api/v1/status` sans jeton, puis avec jeton `lecture` | `401` puis `200` avec la liste des sous-systèmes |
| SA-05 | P1 | Auto | `GET /api/v1/info` avec jeton `lecture` | `200`, `apiVersion` = `1.0.0`, `hostName`, `startedAt` |
| SA-06 | P1 | Auto | Redémarrer la tâche EXO de force, puis vérifier `ready` | La tâche revient seule ; `ready` reste `false` tant que le cœur n'est pas prêt |
| SA-07 | P1 | Auto | Vérifier que `/health/live` et `/health/ready` ne contiennent ni jeton, ni version détaillée, ni chemin de fichier | Aucune fuite |
| SA-08 | P2 | Manuel | Couper le service EXO et ouvrir l'interface | Écran « EXO indisponible », pas de page blanche |

### 3.2 Jetons et appairage (`JT`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| JT-01 | P0 | Auto | Créer un code d'appairage avec un jeton `administration` | `201`, code à 6 chiffres, rôle, `expiresAt` à +5 min |
| JT-02 | P0 | Auto | Créer un code avec un jeton `lecture` ou `pilotage` | `403 forbidden` |
| JT-03 | P0 | Auto | Appairer un téléphone avec un code valide | `201`, jeton renvoyé une seule fois, `deviceType: mobile` |
| JT-04 | P0 | Auto | Rejouer le même code d'appairage | `401`, aucun second jeton |
| JT-05 | P0 | Auto | Appairer avec un code expiré (après 5 min) | `401`, message clair |
| JT-06 | P0 | Auto | 5 échecs d'appairage en moins de 5 min, puis un 6e essai | `429` avec `Retry-After` |
| JT-07 | P0 | Auto | Lister les jetons avec `administration` | La liste ne contient aucune valeur de jeton, seulement `tokenId` |
| JT-08 | P0 | Auto | Révoquer un jeton, puis l'utiliser | `204`, puis `401` sur toute requête ; WebSocket coupé avec `4401` |
| JT-09 | P0 | Auto | Désactiver un jeton (`enabled:false`) puis l'utiliser | `401`, sessions coupées avec `4401` |
| JT-10 | P1 | Auto | Changer le rôle d'un jeton de `lecture` à `pilotage` pendant une session WebSocket | Effet immédiat en HTTP ; la session WebSocket est coupée avec `4401` |
| JT-11 | P1 | Auto | Créer un ticket WebSocket, l'utiliser deux fois | Premier essai accepté, second refusé `4401` |
| JT-12 | P1 | Auto | Ticket WebSocket utilisé après 30 s | Refusé `4401` |
| JT-13 | P1 | Auto | Demander 21 tickets en une minute pour le même appareil | Les 20 premiers sont acceptés, le 21e renvoie `429 rate_limited` |
| JT-14 | P1 | Auto | Vérifier les journaux après un appairage | Le code et le jeton n'apparaissent jamais en clair |

### 3.3 Rôles (`RL`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| RL-01 | P0 | Auto | Avec `lecture` : lister appareils, pièces, plan, caméras, actions, écrans | `200` |
| RL-02 | P0 | Auto | Avec `lecture` : envoyer une commande, lancer une scène, un groupe, une macro | `403 forbidden` pour chaque |
| RL-03 | P0 | Auto | Avec `lecture` : créer, modifier ou supprimer un écran, un groupe, une macro | `403` |
| RL-04 | P0 | Auto | Avec `lecture` : lire le journal d'audit ou gérer les jetons | `403` |
| RL-05 | P0 | Auto | Avec `pilotage` : envoyer une commande autorisée | `202` |
| RL-06 | P0 | Auto | Avec `pilotage` : gérer jetons, groupes, macros, écrans, audit | `403` |
| RL-07 | P0 | Auto | Avec `lecture` : ouvrir le flux ou la capture d'une caméra privée | `403 camera_private` |
| RL-08 | P0 | Auto | Avec `administration` : ouvrir le flux et la capture d'une caméra privée | `201` pour le flux, `200` pour la capture |
| RL-09 | P0 | Auto | Ouvrir une session voix avec un jeton `mobile` (`pilotage`) | `403 panel_required` |
| RL-10 | P0 | Auto | Ouvrir une session voix avec un jeton `panel` en `lecture` | `403` |
| RL-11 | P1 | Auto | Commande sur un appareil dont l'action n'est pas dans `capabilities` | `422 capability_not_supported` |
| RL-12 | P1 | Auto | Action à risque `high` avec `pilotage` sans `X-Confirm: true` | `422 confirmation_required`, aucune exécution |
| RL-13 | P1 | Auto | Action à risque avec `X-Confirm: true` | `202`, commande exécutée une seule fois |
| RL-14 | P1 | Auto | Le client masque un bouton interdit, mais forge la requête | Le serveur refuse : seule la vérification serveur compte |
| RL-15 | P2 | Auto | Appareil `panel` : tenter une action d'administration depuis l'interface kiosque | Action absente et refusée côté serveur |

### 3.4 WebSocket et reconnexion (`WS`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| WS-01 | P0 | Auto | Se connecter avec un ticket valide, envoyer `hello` avec `topics:["house","status"]` | Réception d'un `snapshot` avec `seq`, puis événements |
| WS-02 | P0 | Auto | Se connecter sans ticket ou avec un ticket invalide | Fermeture `4401`, aucun snapshot |
| WS-03 | P0 | Auto | Modifier l'état d'un appareil simulé (client abonné à `house` et `status`) | Événement `state.changed` reçu, bon `topic`, `seq` croissant |
| WS-04 | P0 | Auto | S'abonner à `device:<id>` seulement, puis modifier un autre appareil | Aucun événement de l'autre appareil |
| WS-05 | P0 | Auto | Ouvrir le WebSocket voix avec le ticket d'une session d'une autre platine | Fermeture `4403`, aucune donnée |
| WS-06 | P0 | Auto | Couper le réseau du client 10 s, reconnecter avec `since` | Événements manquants rejoués dans l'ordre, aucun doublon, `seq` continu |
| WS-07 | P0 | Auto | Laisser le client absent plus de 5 min, reconnecter avec `since` | Snapshot complet puis `resync.required` ; le client remplace son état sans redemander de snapshot |
| WS-08 | P0 | Auto | Ne plus répondre aux `ping` | Serveur coupe avec `4408` après environ 30 s |
| WS-09 | P0 | Auto | Révoquer le jeton pendant une session ouverte | Fermeture `4401` |
| WS-10 | P1 | Auto | Vérifier l'intervalle des `ping` | Environ 15 s |
| WS-11 | P1 | Auto | Envoyer 50 messages client invalides | Erreur ou fermeture propre, pas de crash serveur |
| WS-12 | P1 | Auto | Client lent qui ne lit pas plus de 1000 événements | Fermeture `4429`, pas de fuite mémoire |
| WS-13 | P1 | Manuel | Mode avion sur smartphone pendant 20 s, puis retour | Bandeau « Reconnexion en cours », état grisé, puis état à jour |
| WS-14 | P1 | Manuel | Couper le Wi-Fi plus de 30 s | Message « Hors ligne », commandes désactivées, aucun état périmé actif |
| WS-15 | P2 | Auto | Ouvrir 21 sessions d'état | Le 21e ticket est refusé avec `429 session_limit_reached` |

### 3.5 Idempotence (`ID`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| ID-01 | P0 | Auto | Envoyer la même commande deux fois avec la même `Idempotency-Key` | Même `commandId` renvoyé, une seule exécution réelle |
| ID-02 | P0 | Auto | Rejouer la même clé avec un corps différent | `409 idempotency_conflict` |
| ID-03 | P0 | Auto | Rejouer la même clé 1 h plus tard (clé gardée 24 h) | Même réponse, aucune seconde exécution |
| ID-04 | P0 | Auto | Envoyer la même commande avec deux clés différentes | Deux commandes distinctes ; si appareil occupé, `409 device_busy` |
| ID-05 | P1 | Auto | Couper la connexion client juste après l'envoi, puis rejouer avec la même clé | Commande retrouvée par la clé, aucun doublon |
| ID-06 | P1 | Auto | Clé trop courte (moins de 8 caractères) | `422 validation_failed` |
| ID-07 | P1 | Auto | Même clé sur deux clients (deux jetons différents) | Chaque jeton a sa propre commande ; aucune collision |
| ID-08 | P0 | Auto | Même clé texte sur un autre jeton pendant que l'appareil est occupé | L'autre jeton reçoit `409 device_busy` ; le jeton d'origine garde sa réponse sans nouvelle exécution |
| ID-09 | P0 | Auto | Rejouer une clé avec le même corps (succès ou erreur) | Statut et corps d'origine conservés exactement, octet pour octet |

### 3.6 Commandes, scènes, groupes et macros (`CM`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| CM-01 | P0 | Auto | `POST /commands` lumière `setLevel` 40 | `202`, `pending`, puis `command.updated` `done`, état réel à 40 |
| CM-02 | P0 | Auto | Lire l'état de l'appareil avant confirmation | L'interface ne montre pas 40 avant l'événement `done` |
| CM-03 | P0 | Auto | Commande sur appareil hors ligne | `503 device_offline`, aucune commande créée |
| CM-04 | P0 | Auto | Commande sur appareil lent (8 s) avec `timeoutMs: 5000` | Statut `timeout`, aucune fausse confirmation |
| CM-05 | P0 | Auto | Deuxième commande sur le même appareil pendant `running` | `409 device_busy` |
| CM-06 | P0 | Auto | Valeur hors plage (`level: 150`) | `422 validation_failed` |
| CM-07 | P0 | Auto | Appareil inconnu | `404 not_found` |
| CM-08 | P0 | Auto | Lot de 3 commandes, une échoue | `partial` avec `results` par élément ; échec visible |
| CM-09 | P0 | Auto | Lancer une scène à risque sans `X-Confirm: true` | `422 confirmation_required`, aucune exécution |
| CM-10 | P0 | Auto | Lancer une scène normale | `202`, commande `done`, état des appareils simulés modifié |
| CM-11 | P1 | Auto | Groupe de 4 appareils dont 1 hors ligne | `partial`, 3 succès, 1 échec détaillé |
| CM-12 | P1 | Auto | Macro : étape 1, attente 2 s, étape 2 | Étape 2 après délai, ordre respecté |
| CM-13 | P1 | Auto | Macro avec échec à l'étape 1 et `stopOnError: true` | Arrêt après l'étape 1, visible dans `results` |
| CM-14 | P1 | Auto | Déplacer un appareil avec `POST /floorplan/commands` (`updateItem`, `expectedVersion` correct) | `202`, `floorplan.item.changed`, plan rechargé |
| CM-15 | P1 | Auto | Modifier le plan avec une mauvaise `expectedVersion` | `409 version_conflict` |
| CM-16 | P1 | Auto | Modifier le plan avec un jeton `lecture` | `403` |
| CM-17 | P1 | Auto | Question texte à l'assistant | `200` avec `AssistantAnswer`, ou `202` avec `Command` contenant `conversationId`, puis `assistant.final` |
| CM-18 | P2 | Auto | Lire la carte réseau | `200`, champs attendus, pas de secret |
| CM-19 | P2 | Auto | Vérifier le journal d'audit après une commande | Entrée avec jeton, cible, action, résultat ; aucun paramètre sensible |

### 3.7 Vidéo (`VD`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| VD-01 | P0 | Auto | Lister les caméras | `200`, `online`, `private`, `streamAvailable` corrects |
| VD-02 | P0 | Auto | Ouvrir une session de flux sur caméra simulée en ligne | `201`, `playUrl`, `protocol: webrtc`, expiration à 60 s |
| VD-03 | P0 | Auto | Vérifier que `playUrl` ne contient pas d'identifiant de caméra durable | Seule une session courte est présente |
| VD-04 | P0 | Manuel | Lire le flux dans le navigateur (PC, smartphone, Pi) | Image vidéo fluide, latence faible, son selon camera |
| VD-05 | P0 | Auto | Ouvrir le flux ou la capture d'une caméra privée avec `lecture` | `403 camera_private` |
| VD-06 | P0 | Auto | Ouvrir le flux ou la capture d'une caméra privée avec `administration` | Flux visible (`201`), capture valide (`200`) |
| VD-07 | P0 | Auto | Ouvrir 3 sessions sur la même caméra depuis le même appareil | Les 2 premières sont acceptées, la 3e renvoie `429 stream_limit_reached` |
| VD-08 | P0 | Auto | Fermer la tuile vidéo | `DELETE` appelé, session fermée, ressources libérées |
| VD-09 | P0 | Auto | Passer l'onglet en arrière-plan | Flux coupé, session arrêtée |
| VD-10 | P1 | Auto + Manuel | Attendre l'expiration de la session (60 s) | Serveur : session refusée après expiration et nouvelle session possible (`test_api_stream_sessions`). PWA : renouvellement automatique vers 50 s avant l'expiration, puis reprise du flux ; vérifié dans le navigateur avec le TTL réel de 60 s. Échec vérifié avec une session raccourcie et une réponse 503 simulée : message « Renouvellement du flux vidéo impossible : ... » et bouton « Réessayer ». |
| VD-11 | P1 | Auto | Capture unique `POST /snapshot` | `200`, image JPEG valide |
| VD-12 | P1 | Auto | Caméra hors ligne : flux et capture | `503 device_offline`, pas de blocage interface |
| VD-13 | P1 | Auto | Vérifier l'audit après ouverture de flux | Entrée d'audit avec cible `camera:<id>`, sans `playUrl` ni identifiant de session |
| VD-14 | P1 | Manuel | Mode kiosque Pi : une seule tuile vidéo active | L'ouverture d'une 2e tuile arrête la 1re |
| VD-15 | P2 | Manuel | Coupure réseau pendant 10 s en lecture vidéo | Message visible, reprise ou bouton « Réessayer » |

### 3.8 Voix sur la platine (`VX`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| VX-01 | P0 | Auto | `POST /voice/sessions` avec jeton `panel` `pilotage` | `201`, `voiceSessionId`, `wsUrl` avec ticket, `expiresIn` |
| VX-02 | P0 | Auto | Messages binaires sans `voice.start` | Refus, aucun envoi au STT |
| VX-03 | P0 | Auto | Appui « Parler », phrase courte, relâchement | `voice.started`, `voice.partial`, `voice.final`, `voice.reply`, `voice.audio`, `voice.ended` |
| VX-04 | P0 | Auto | Le micro est coupé après relâchement | Plus aucune trame acceptée avant un nouveau `voice.start` |
| VX-05 | P0 | Auto | Appui maintenu plus de 30 s | Coupure automatique, `voice.ended` avec `reason: max_duration` |
| VX-06 | P0 | Auto | `DELETE /voice/sessions/{id}` pendant l'écoute | Session arrêtée, micro libéré, aucune commande exécutée |
| VX-07 | P0 | Auto | Ouvrir une 2e session voix sur la même platine | `409 conflict`, une seule session active |
| VX-08 | P0 | Auto | Trame binaire de plus de 64 Ko | Refus propre, pas de crash |
| VX-09 | P0 | Auto | Voix sans aucun son (silence) | `voice.ended` avec `reason: no_speech`, aucune commande exécutée |
| VX-10 | P0 | Manuel | Phrase réelle « allume la lumière du salon » sur Pi | Phrase comprise, action exécutée, réponse texte et voix |
| VX-11 | P1 | Auto | Ticket voix expiré avant connexion | Fermeture `4401` |
| VX-12 | P1 | Auto | Révocation du jeton pendant une session voix | Fermeture `4401`, micro coupé |
| VX-13 | P1 | Auto | Vérifier qu'aucun enregistrement n'est conservé par défaut | Fichier de réponse supprimé au plus 60 s après la fin de la session ; aucun autre fichier audio |
| VX-14 | P1 | Manuel | Voyant « Micro actif » et bouton d'arrêt d'urgence | Visibles et fonctionnels |
| VX-15 | P2 | Manuel | Qualité audio sur le haut-parleur du Pi | Réponse TTS récupérée par `GET /voice/audio/{audioId}`, audible et compréhensible |

### 3.9 Écrans configurables et interface web (`UI`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| UI-01 | P0 | Auto | `GET /ui/layout?device=panel` sans écran spécifique | Renvoie l'écran par défaut |
| UI-02 | P0 | Auto | Créer un écran « Platine entrée » avec boutons, plan, liste à filtres, vocaux | `201`, révision 1 |
| UI-03 | P0 | Auto | `GET /ui/layout?device=panel` après création | Renvoie « Platine entrée » |
| UI-04 | P0 | Auto | Modifier l'écran avec `revision` correcte | `200`, révision +1 |
| UI-05 | P0 | Auto | Modifier l'écran avec une `revision` ancienne | `409 version_conflict`, aucune perte |
| UI-06 | P0 | Auto | Modifier l'écran avec `lecture` ou `pilotage` | `403` |
| UI-07 | P0 | Auto | Dupliquer un écran | `201`, copie indépendante |
| UI-08 | P0 | Auto | Supprimer l'écran par défaut | `409 conflict`, suppression refusée |
| UI-09 | P0 | Auto | Modifier un écran pendant qu'un client l'affiche | Événement `ui.layout`, le client recharge l'écran |
| UI-10 | P0 | Auto | Écran contenant une action supprimée ou invalide | Le client affiche l'écran sans erreur bloquante, bouton en erreur claire |
| UI-11 | P0 | Manuel | Même écran sur smartphone, PC et Pi | Disposition adaptée, boutons tactiles ≥ 48 px, aucun débordement |
| UI-12 | P0 | Manuel | Navigation par preset de boutons | Chaque bouton lance la bonne action |
| UI-13 | P0 | Manuel | Navigation par le plan | Clic sur une pièce ou un appareil ouvre la commande ou l'écran cible |
| UI-14 | P0 | Manuel | Navigation par liste avec filtres (pièce, type, état, recherche) | Filtres combinables, résultat correct |
| UI-15 | P0 | Manuel | Groupe de tuiles : commande d'un groupe | Résultat par élément visible, échec partiel signalé |
| UI-16 | P0 | Manuel | Curseur de niveau sur un appareil simulé | Envoi unique après relâchement ou cadence limitée, pas de rafale |
| UI-17 | P0 | Manuel | Action à risque depuis l'interface | Confirmation en deux temps obligatoire |
| UI-18 | P0 | Manuel | Rafraîchir la page ou rouvrir l'application | État rechargé depuis le snapshot, pas d'état local périmé |
| UI-19 | P1 | Auto | Accès à l'interface sur un jeton `lecture` | Boutons d'action masqués ou désactivés ; commandes refusées |
| UI-20 | P1 | Manuel | Écran non configurable en mode kiosque verrouillé | Aucun accès à l'édition sur le Pi |
| UI-21 | P1 | Manuel | Mise à jour de l'interface par service worker | Nouvelle version chargée ; en cas d'échec, ancienne version conservée |
| UI-22 | P1 | Manuel | Utilisation tactile du Pi en plein jour | Contraste lisible, zones tactiles suffisantes |
| UI-23 | P1 | Auto | Créer un nouvel appareil simulé | Il apparaît dans les listes et le catalogue sans modifier l'écran |
| UI-24 | P2 | Manuel | Rotation smartphone et redimensionnement PC | Aucune perte de fonction, pas de contenu coupé |
| UI-25 | P0 | Auto | Écran avec widget de type inconnu : création, puis affichage d'un écran existant qui en contient un | Création refusée `422 validation_failed` ; à l'affichage, widget ignoré avec message, reste de l'écran affiché |
| UI-26 | P0 | Auto | Rejouer l'appairage sur le Pi après révocation | Nouveau jeton, session WebSocket rétablie |
| UI-27 | P1 | Manuel | Redémarrage électrique du Pi | Interface de la platine disponible sans intervention |

### 3.10 Sécurité transverse (`SC`)

| ID | Prio | Type | Scénario | Attendu |
|---|---|---|---|---|
| SC-01 | P0 | Auto | Requête HTTP sans TLS hors `localhost` | Refus ou redirection, aucun jeton en clair |
| SC-02 | P0 | Auto | En-tête `Authorization` avec jeton d'un autre appareil | Refus si révoqué ou expiré |
| SC-03 | P0 | Auto | Corps HTTP de plus de 1 Mo | `413 payload_too_large`, pas de crash |
| SC-04 | P0 | Auto | Trop de commandes par minute (au-delà de 60 par appareil) | `429 rate_limited` |
| SC-05 | P0 | Auto | Injecter du HTML ou du script dans un nom d'appareil ou un libellé d'écran | Affiché comme texte, jamais exécuté |
| SC-06 | P0 | Auto | Vérifier les journaux et l'audit | Aucun jeton, ticket, mot de passe caméra ou secret |
| SC-07 | P1 | Auto | Accès direct à l'API depuis Internet | Inaccessible : seul le réseau local ou Tailscale répond |

## 4. Critères d'acceptation par étape

Une étape est acceptée si tous ses critères sont vrais. Les cas `P0` de
l'étape doivent être `OK`. Un cas `P0` en `KO` bloque le passage à l'étape
suivante. Chaque cas est exécuté à l'étape où ses routes et son interface
existent.

### Étape 0 — Préparation HAL9000

Cas associés : aucun cas d'API.
- Fiche machine validée : OS, Qt 6.9 avec QtHttpServer et QtWebSockets,
  processeur, mémoire, disque, carte graphique, ports, réseau.
- Binaire de test T-02 : au moins 12 appareils simulés, un appareil lent
  (8 s), un hors ligne, une caméra privée, une caméra hors ligne.
- Script T-03 : YAML OpenAPI valide, tous les exemples valides, échec si un
  champ obligatoire manque.
- Aucun port API n'est encore ouvert.

### Étape 1 — Socle API

Cas associés : `SA-01` à `SA-07`, `JT-01` à `JT-07`, `JT-14`, `RL-04`,
`SC-01`, `SC-02`, `SC-03`, `SC-06`.
- Ces cas passent.
- Le service EXO (cœur + API dans un seul processus) démarre après le cœur,
  s'arrête proprement et revient seul après un arrêt forcé (SA-06).
- `https://exo.hal9000.local/health/ready` répond via Caddy. Le port 8642
  écoute seulement sur `127.0.0.1`.
- Un jeton révoqué est refusé en moins de 5 s.
- Le journal d'audit contient toute création, modification ou action, sans
  secret.
- L'interface Qt existante n'est pas régressée (lancement, plan 2D,
  commandes).

### Étape 2 — État et WebSocket

Cas associés : `WS-01` à `WS-12`, `WS-15`, `JT-08` à `JT-13`, `CM-18`.
- Ces cas passent.
- Une coupure de 10 s est reprise sans perte ni doublon.
- Au-delà de 5 min ou en cas de trou de séquence, un snapshot complet est
  renvoyé puis `resync.required`. Le client remplace son état par le
  snapshot et ne redemande pas de second snapshot.
- Un client ne reçoit que les sujets autorisés.
- Une session sans battement de cœur est coupée en moins de 45 s.
- Une révocation, une désactivation ou un changement de rôle coupe les
  sessions WebSocket avec `4401`.

### Étape 3 — Actions complètes

Cas associés : `CM-01` à `CM-17`, `CM-19`, `ID-01` à `ID-07`, `RL-02`,
`RL-05`, `RL-11`, `RL-12`, `RL-13`, `RL-14`, `SC-04`.
- Ces cas passent.
- Toute action visible dans EXO figure dans `/api/v1/actions`.
- Une panne d'appareil ne produit jamais de succès affiché.
- Un lot, un groupe ou une macro en échec partiel donne `partial` et le
  détail par élément.
- Rejouer une `Idempotency-Key` ne provoque jamais de seconde exécution.
- Une action à risque ou une scène à confirmer exige `X-Confirm: true`.
- Toute modification du plan passe par `POST /floorplan/commands` avec
  `expectedVersion`.

### Étape 4 — Vidéo

Cas associés : `VD-01` à `VD-13`, `RL-07`, `RL-08`.
- Ces cas passent (VD-04 est une vérification manuelle sur PC, smartphone et
  Pi).
- Le flux WebRTC s'affiche sur smartphone, PC et Pi, sans identifiant de
  caméra dans le navigateur.
- Caméra privée : refusée en `lecture` pour le flux et la capture, autorisée
  en `administration`.
- Les sessions expirent et se ferment proprement (onglet caché, tuile
  fermée). La limite est de 2 sessions par caméra et par appareil (1 en
  mode kiosque).
- VD-10 : la PWA renouvelle automatiquement la session avant son expiration
  (vers 50 s pour un TTL de 60 s, ou à mi-vie pour une session plus courte).
  Vérifié dans le navigateur avec le TTL réel de 60 s : ancienne session
  fermée, nouvelle session ouverte et flux repris. En cas d'échec (vérifié
  avec une session raccourcie et une réponse 503 simulée), un message clair et
  le bouton « Réessayer » sont affichés.
- La charge de 3 flux simultanés est mesurée et ne dégrade pas le cœur EXO.
- `VD-14` est vérifié à l'étape 7, `VD-15` à l'étape 6.

### Étape 5 — Voix sur Pi

Cas associés : `VX-01` à `VX-15`, `RL-09`, `RL-10`.
- Ces cas passent.
- Une phrase réelle est comprise et exécutée sur le Pi (VX-10).
- Le micro est actif seulement pendant l'appui ; voyant et arrêt d'urgence
  fonctionnels.
- Une platine ne peut ouvrir qu'une session voix.
- Le relâchement ou l'erreur coupe toujours le micro.
- La réponse vocale passe par `GET /voice/audio/{audioId}` et le fichier est
  supprimé au plus 60 s après la fin de la session.

### Étape 6 — Écrans configurables et interface web

Cas associés : `UI-01` à `UI-19`, `UI-21` à `UI-26`, `SA-08`, `WS-13`,
`WS-14`, `VD-15`, `RL-01`, `RL-03`, `RL-06`, `RL-15`, `SC-05`.
- Ces cas passent.
- Un écran « Platine entrée » se configure dans la PWA en mode
  administration (T-43), puis s'affiche sur les trois clients sans
  modification de code.
- Les trois navigations fonctionnent : presets de boutons, plan, listes avec
  filtres.
- Le mode kiosque verrouillé n'expose jamais l'édition (UI-20 vérifié à
  l'étape 7).
- Une modification d'écran s'applique en direct ou au rechargement, sans état
  local périmé.
- Un widget inconnu est refusé à l'écriture (`422`) et ignoré à l'affichage
  avec un message (UI-25).
- Les tests d'affichage manuels (UI-11 à UI-17) sont validés sur au moins un
  smartphone, un PC et le Pi.

### Étape 7 — Kiosque Pi et accès distant

Cas associés : `UI-20`, `UI-27`, `VD-14`, `SC-07`.
- Ces cas passent.
- Redémarrage électrique du Pi sans intervention (UI-27).
- Accès depuis le réseau mobile via Tailscale : interface et WebSocket
  fonctionnels.
- Aucun port n'est redirigé sur la box (`SC-07`).
- Un jeton de platine révoqué bloque l'accès au prochain démarrage.
- Les parcours complets sont rejoués de bout en bout : santé, appairage,
  commande, vidéo, voix, écran.

## 5. Couverture minimale par domaine

| Domaine | Cas `P0` | Cas total | Automatisés |
|---|---|---|---|
| Santé | 4 | 8 | 7 |
| Jetons | 9 | 14 | 14 |
| Rôles | 10 | 15 | 15 |
| WebSocket et reconnexion | 9 | 15 | 13 |
| Idempotence | 4 | 7 | 7 |
| Commandes | 10 | 19 | 19 |
| Vidéo | 9 | 15 | 12 |
| Voix | 10 | 15 | 12 |
| Écrans et interface | 20 | 27 | 14 |
| Sécurité transverse | 6 | 7 | 7 |

Taux cible avant mise en service : 100 % des cas `P0` `OK`, au moins 95 %
des cas `P1` `OK`, aucun défaut ouvert de gravité haute ou critique.

## 6. Gravité des défauts

| Gravité | Définition | Effet |
|---|---|---|
| Critique | Commande dangereuse exécutée sans autorisation, secret exposé, perte de données | Blocage immédiat |
| Haute | État faux affiché, micro resté actif, jeton non révocable, crash du cœur | Blocage de l'étape |
| Moyenne | Fonction partielle, erreur peu claire, reconnexion lente | Correction avant mise en service |
| Basse | Confort, libellé, lenteur mineure | Correction planifiée |

## 7. Preuves attendues

- Rapport d'exécution avec le résultat de chaque cas.
- Journaux des tests automatisés et sortie du validateur de contrat.
- Captures d'écran des tests manuels sur smartphone, PC et Pi.
- Journal d'audit d'une session complète.
- Mesure de latence : commande envoyée → état confirmé affiché ; appui →
  première réponse vocale ; ouverture d'un flux vidéo.
