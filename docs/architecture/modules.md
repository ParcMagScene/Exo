# NOTE : Depuis la migration 2026-05, tous les chemins EXO sont sous D:/EXO/<nom>/ (voir docs/index.md).
# Index des modules EXO

Mis à jour 2026-12-19 (module Appareils : noms box Orange, OUI IEEE, cycle hors ligne).

## Python — couche partagée `python/shared/`

| Module                  | Rôle                                                              |
|-------------------------|-------------------------------------------------------------------|
| `base_service`          | `BaseService(name, port)` : WS, ping, circuit-breaker, retry      |
| `log_manager`           | Logger JSON-line, rotation 10 MB×3, `ContextVar` request/session  |
| `log_event`             | Helper `log_event(logger, domaine, évènement, **ctx)` (nouveau)   |
| `hardening`             | `safe_json_*`, `with_timeout`, `RateLimiter`, `debounce_async`,
                            `install_global_excepthook`, `preflight_*`         |
| `ws_resilient`          | `WsBackoff`, `parse_ws_message`, `safe_send_json`, reconnect loop |
| `config_validator`      | `validate_config_file(...) → ConfigValidationReport`              |
| `config_manager`        | Singleton de configuration (lecture `config/exo_v9.json`)         |
| `security_manager`      | Politique de sécurité côté service                                |
| `supervisor_manager`    | Supervision intra-service                                         |
| `trace_manager`         | Traces structurées                                                |
| `metrics_manager`       | Métriques temps réel                                              |
| `error_manager`         | `ExoError` + catégorisation                                       |
| `resilience`            | `CircuitBreaker`                                                  |
| `singleton_guard`       | `ensure_single_instance`                                          |
| `graceful_shutdown`     | Arrêt propre                                                      |
| `cache`                 | Cache mémoire bornée                                              |

## Python — services applicatifs

Voir `docs/architecture/services.md` pour la liste exhaustive (ports,
venvs, fichiers).

## Python — orchestrateur `python/orchestrator/`

- `exo_server.py` (entrée principale, port 8765, validation `exo_v9.json`).
- Moteurs : routage WS, supervision globale, dispatch NLU/contexte/planner.
- Les modules suffixés `_vX` (versions historiques) sont gelés (zones
  intouchables, cf. `docs/AUDIT_PRE_NETTOYAGE_2026-05-16.md`).

## Python — domaines métier

- `python/domotique/` — pont domotique.
- `python/network/` — utilitaires réseau partagés.
- `python/memory/` — index vectoriel FAISS + persistance.
- `python/nlu/`, `python/context/`, `python/planner/`,
  `python/executor/`, `python/verifier/` — chaîne intent → action.
- `python/tools/` — outils LLM + service système.
- `python/websearch/`, `python/news/`, `python/knowledge/` — IO externes.
- `python/stt/`, `python/tts/`, `python/vad/`, `python/wakeword/` — audio.

## Module Appareils (Maison > Appareils)

Chaîne : `NetworkMapService` (8790) → `NetworkMapManager` → `HomeGraphManager` (8784) → `MaisonPage.qml`.
Chaque pastille affiche le nom, le type, le fabricant, l'adresse MAC et l'adresse IP,
avec un voyant vert en ligne et rouge hors ligne.

### Noms de la box Orange

- Fichier : `config/network_names.json` (mapping MAC → nom).
- Format : clé MAC avec `:` ou `-`, valeurs texte. Les clés sont normalisées en
  majuscules avec `:` et les valeurs sont nettoyées des espaces.
- Exemple :
  ```json
  {
    "30:76:F5:B0:A6:98": "Somfy box",
    "20:43:A8:A1:86:10": "Litière Titus"
  }
  ```
- Chargé par `NetworkMapManager`. Le fichier est relu avant chaque scan
  (`_reload_names`) dans `scan_full()` et `scan_fast()` : une modification
  s'applique au scan suivant, sans redémarrer EXO.
- Appliqué par MAC avant la classification (`_apply_names`), pour que le
  classificateur utilise le nom lisible (`Somfy box` → `shutter`, `Litière Titus` → `litter`).
- `topology_builder.py` préfère `name` à `hostname`.
- Fichier absent ou JSON invalide : liste vide, le scan continue sans erreur.

### Détection du fabricant (OUI IEEE)

- Base : `config/oui.txt`, format IEEE `XX-XX-XX   (hex)   Nom du fabricant`.
  Chemin modifiable avec `EXO_OUI_FILE`.
- Chargée au démarrage par `VendorLookup` (via `NetworkMapManager(oui_path=...)`).
  Le journal indique `Loaded N OUI entries from D:\EXO\config\oui.txt`.
- `ARPScanner` interroge `VendorLookup.lookup(mac)` pour chaque MAC et remplit
  le champ `vendor`. MAC inconnue ou privée : `vendor` vide.
- Fichier absent : recherche de fabricant désactivée, le scan continue.
- Les fabricants sont utilisés par `DeviceClassifier` et affichés sur les pastilles
  (champ « Fabricant »).

### Cycle hors ligne et persistance

- Un appareil réseau est identifié par sa MAC (ou son IP) dans HomeGraph.
- Après chaque scan réseau, `HomeGraphManager.mark_missing_offline("network", devices)`
  incrémente `missed_scans` pour les appareils absents.
- Seuil : `OFFLINE_AFTER_MISSED_SCANS = 2`. Après un seul scan manqué, l'appareil
  reste en ligne. Il passe hors ligne après deux scans consécutifs sans être vu.
- Un appareil hors ligne reste dans le graphe : sa pastille reste affichée avec
  une bordure rouge et un voyant rouge.
- Quand il réapparaît dans un scan, `merge_devices()` le repasse en ligne
  (`online = true`, `missed_scans = 0`).
- Les appareils hors ligne sont sauvegardés dans `config/homegraph_state.json`
  (chemin modifiable avec `EXO_HOMEGRAPH_STATE_FILE`), en écriture atomique.
  Seuls les appareils hors ligne sont écrits.
- Au démarrage, `HomeGraphManager` restaure ces appareils hors ligne avec leurs
  champs (nom, type, fabricant, MAC, IP, source, état) et leur compteur.
- Le fichier d'état local est ignoré par Git (`.gitignore`).

### Tests

Dans `tests/python/test_domotique.py` : `test_names_file_reloaded_on_each_scan`,
`test_names_file_types_applied_before_classification`, `test_lookup_from_config_oui_file`,
`test_manager_vendor_with_config_oui_file`, `test_missing_network_device_stays_displayed_offline`,
`test_online_device_needs_consecutive_missed_scans`,
`test_offline_devices_saved_and_restored_at_startup`,
`test_startup_refresh_keeps_restored_offline_device`.

## Services natifs

- `services/orpheus/server_ws.py` + `server_gguf.py` — backend TTS Orpheus
  3B FR GGUF Q8 (port 8767). **Zone strictement intouchable.**

## C++ — application Qt (`app/`)

| Sous-module          | Contenu (résumé)                                            |
|----------------------|-------------------------------------------------------------|
| `app/main.cpp`       | Point d'entrée Qt                                           |
| `app/audio/`         | `AudioEngine`, `VoicePipeline`, `WebSocketClient`,
                         `OrpheusDecoder` — **zones intouchables**           |
| `app/core/`          | Cœur applicatif (état, dispatch)                            |
| `app/floorplan/`     | Plan d'étage / spatial                                      |
| `app/llm/`           | Interface LLM côté client                                   |
| `app/safeboot/`      | Démarrage protégé                                           |
| `app/simulation/`    | Mode simulation                                             |
| `app/spatialcognition/`, `app/spatialsecurity/` | Cognition spatiale     |
| `app/test/`          | Tests C++ (non modifiés)                                    |
| `app/utils/`         | `Hardening.h` (LatencyWatchdog opt-in), `SafeIO.h`,
                         `WeatherManager`                                    |
| `app/vision/`        | Vision                                                      |

## QML (`qml/`)

50 fichiers, **zones intouchables** (aucun `id`, aucun layout ne doit
bouger).

## Build C++

Qt 6.9.3 / CMake / MSVC 2022, sortie
`D:/EXO/build/Release/RaspberryAssistant.exe`.

## Tests Python

Répertoire `tests/python/` (venv `.venv` requis pour pytest). Aucun test
existant ne doit être modifié — seuls de nouveaux tests sont ajoutés.
Dernières additions (2026-05-16) : `test_log_event.py`,
`test_config_validator.py` (en complément de `test_ws_resilient.py`).
