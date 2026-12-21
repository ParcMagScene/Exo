# Fiche machine HAL9000 — préparation de l'API de pilotage EXO

Cette fiche documente la machine HAL9000, hôte permanent du cœur EXO et de
l'API de pilotage v1. Elle correspond au ticket T-01 de
`docs/architecture/api-v1-tickets.md`.

## 1. Méthode du relevé

- Relevé fait le 2026-12-21 sur HAL9000, en PowerShell (droits utilisateur).
- Sources : `Get-CimInstance`, `Get-Disk`, `Get-Partition`,
  `Get-NetTCPConnection`, `Get-NetUDPEndpoint`, `netsh`, `nvidia-smi`,
  test d'écoute TCP local, et lecture de `D:/EXO/CMakeLists.txt`.
- Les ports TCP prévus sont confirmés libres par un test d'écoute sur
  `127.0.0.1` et par la liste des ports en écoute.
- Les plages de ports exclues par Windows sont `50000-50059` (TCP et UDP).
  Aucun port prévu n'y figure.

## 2. Identité et système d'exploitation

| Élément | Valeur |
|---|---|
| Nom d'hôte | `HAL9000` |
| Carte mère | ASUS (`System Product Name`) |
| Système | Windows 11 Professionnel, build 26300, 64 bits |
| Processeur | Intel Core i9-11900KF, 8 cœurs, 16 fils, 3,50 GHz |
| Mémoire | 63,8 Go de RAM |
| Outils | CMake 4.1.2 ; Visual Studio 2022 Build Tools 17.14.36616.10 ; Python ; Node.js ; Git |

### Services Windows (décision)

- HAL9000 tourne sous Windows 11. Il n'y a pas de systemd.
- Les services sont déclarés dans le **Planificateur de tâches** Windows :
  démarrage de session Windows et relance en cas d'échec.
- Un seul service EXO porte le cœur et l'API : ce sont deux modules du même
  processus `RaspberryAssistant`. Il n'y a pas de service API séparé.
- Trois tâches au total : `EXO` (cœur + API), `Caddy` (proxy TLS local) et
  `go2rtc` (passerelle vidéo).
- Les fichiers sont `deploy/hal9000/exo-core.task.xml`,
  `deploy/hal9000/go2rtc.task.xml` et `deploy/hal9000/install-services.ps1`.
  Le script enregistre les tâches avec `schtasks`.
- Le détail d'installation et de diagnostic est dans
  `docs/architecture/api-exploitation.md` (ticket T-11).

## 3. Qt 6.9 et modules

| Élément | Valeur | Emplacement |
|---|---|---|
| Qt | 6.9.3, kit MSVC 2022 x64 | `C:\Qt\6.9.3\msvc2022_64` |
| QtHttpServer | 6.9.3.0 (`Qt6HttpServer.dll`) | `bin/`, `include/QtHttpServer/`, `lib/cmake/Qt6HttpServer/` |
| QtWebSockets | 6.9.3.0 (`Qt6WebSockets.dll`) | `bin/`, `include/QtWebSockets/`, `lib/cmake/Qt6WebSockets/`, module QML `QtWebSockets` |
| QtNetwork | 6.9.3.0 (`Qt6Network.dll`) | dépendance de QtHttpServer |
| Kit MinGW | 6.9.3 | `C:\Qt\6.9.3\mingw_64` (présent, non utilisé par le projet) |

Constats :

- Les deux modules nécessaires à l'API (`Qt6::HttpServer` et
  `Qt6::WebSockets`) sont installés dans le kit MSVC 2022 x64.
- Le projet compile en C++17 avec Qt 6.9.3
  (`CMAKE_PREFIX_PATH=C:/Qt/6.9.3/msvc2022_64`).
- `D:/EXO/CMakeLists.txt` demande `Qt6 6.5` et liste `Core, Quick,
  QuickControls2, Widgets, Network, Multimedia, MultimediaWidgets,
  TextToSpeech, WebSockets, Sql`.
- `Qt6::HttpServer` n'est pas encore demandé ni lié. Le ticket T-04 doit
  l'ajouter à `find_package` et à `target_link_libraries`.
- `Qt6::WebSockets` est déjà lié.

## 4. Ports prévus

| Port | Protocole | Service prévu | Adresse d'écoute prévue | État au relevé |
|---|---|---|---|---|
| 8642 | TCP | API EXO v1 (QtHttpServer, dans le processus EXO) | `127.0.0.1` | Libre |
| 443 | TCP | Proxy TLS local Caddy (`https://exo.hal9000.local`) | Réseau local, Tailscale ensuite | Libre |
| 80 | TCP | Caddy, redirection HTTP vers HTTPS | Réseau local | Libre |
| 1984 | TCP | go2rtc, API et console | `127.0.0.1` | Libre |
| 8555 | TCP | go2rtc, WebRTC sur TCP | Réseau local, Tailscale ensuite | Libre |
| 8555 | UDP | go2rtc, WebRTC sur UDP | Réseau local, Tailscale ensuite | Aucun écouteur ; à reconfirmer au démarrage en T-28 |
| 8554 | TCP | go2rtc, RTSP local (optionnel) | `127.0.0.1` | Libre |

Précisions :

- Les ports 8765 à 8783 sont occupés par les services Python EXO actifs
  (orchestrateur, STT, TTS, VAD, wakeword, mémoire, NLU, outils, etc.) et
  le port 8769 par `whisper-server`.
- D'autres ports sont occupés par des applications du bureau (AnyDesk,
  StreamDeck, Logitech, etc.). Aucun ne touche les ports prévus.
- Les services domotique (8784 à 8791) n'écoutaient pas au moment du relevé.
- Le numéro de port de l'API (8642) est retenu pour la production. Il est
  inscrit dans `config/api/api.json` en T-05.
- Les ports de test sont définis dans `docs/architecture/api-v1-tests.md` §2
  (API 8652, proxy 4443, go2rtc 1994 et 8565). Ils ne touchent aucun port de
  production.
- 8642, 1984 et 8554 restent sur `127.0.0.1`. Seuls Caddy (443) et go2rtc
  (8555) ont besoin du réseau local.
- Le pare-feu Windows est actif sur les profils Domain, Private et Public,
  avec blocage des connexions entrantes non demandées. T-11 crée uniquement
  les règles entrantes utiles (443, 8555), sans règle pour 8642 ni 1984.
- L'absence de redirection de port sur la box vers HAL9000 est vérifiée en
  T-48 (test SC-07).

## 5. Disques

| Lettre | Disque physique | Type | Taille | Libre | Contenu |
|---|---|---|---|---|---|
| `C:` | Samsung SSD 980 PRO 1TB | NVMe | 930,4 Go | 495,8 Go | Windows, Qt 6.9.3, CMake, Build Tools |
| `D:` | OCZ-AGILITY3 | SATA SSD | 111,8 Go | 74,7 Go | Volume EXO : code, config, docs, logs |
| `E:` | WDC WD40EFRX-68N32N0 | SATA HDD | 3 726 Go | 3 632,2 Go | Données personnelles |
| `F:` | Samsung SSD 970 EVO Plus 1TB | NVMe | 931,5 Go | 531,8 Go | Jeux |
| `G:` | Google Drive (virtuel) | FAT32 | 100 Go | 80,5 Go | Google Drive |

Précisions :

- Les données de l'API sont petites : fichiers JSON de configuration et
  d'écrans, jetons hachés, journal d'audit avec rotation.
- Les 74,7 Go libres de `D:` suffisent. Les données prévues restent sous
  `D:/EXO/config/api/` et `D:/EXO/logs/audit/`.
- `D:` est un SSD SATA ancien (OCZ Agility 3). Il ne doit pas porter de
  cache vidéo lourd. go2rtc garde ses tampons en mémoire.

## 6. Carte vidéo

| Carte | Mémoire | Pilote | Usage EXO |
|---|---|---|---|
| AMD Radeon RX 6750 XT | 12 Go | 32.0.12033.1030 | STT Whisper.cpp en Vulkan |
| NVIDIA GeForce RTX 3070 | 8 Go | 610.88 | TTS Orpheus 3B GGUF en CUDA |

Précisions :

- `Get-CimInstance Win32_VideoController` indique 4 Go pour chaque carte
  (limite de WMI). Les valeurs ci-dessus viennent du registre et de
  `nvidia-smi`.
- L'API et la passerelle go2rtc n'ont pas besoin du GPU : go2rtc relaie les
  flux, et le navigateur décode la vidéo côté client.
- Aucun changement des usages GPU existants n'est prévu.
- La charge de 3 flux simultanés est mesurée en T-49 (étape 4).

## 7. Réseau

| Élément | Valeur |
|---|---|
| Nom d'hôte | `HAL9000` |
| Interface active | Wi-Fi, Intel Wi-Fi 6 AX201 160 MHz |
| Adresse MAC Wi-Fi | `DC:21:48:7E:05:EA` |
| Adresse IPv4 | `192.168.1.40/24` |
| Passerelle | `192.168.1.1` |
| DNS (Wi-Fi) | `192.168.1.1` |
| Liaison | 229 Mbps |
| Ethernet | Intel I225-V (04:42:1A:98:AE:F6), déconnectée |
| Bluetooth | Déconnecté |
| Tailscale | Non installé |
| Caddy | Non installé |
| go2rtc | Non installé |

Précisions :

- Les seules autres adresses IPv4 sont des adresses automatiques
  `169.254.x.x` sur des interfaces déconnectées. Elles ne servent pas.
- Aucun service Bonjour n'est installé. `exo.hal9000.local` ne se résout pas
  encore.
- T-11 doit faire résoudre `exo.hal9000.local` vers HAL9000 : entrée DNS sur
  la box, fichier `hosts` des clients, ou MagicDNS via Tailscale en T-48.
- T-11 installe Caddy et crée le certificat local. T-28 installe go2rtc.
  T-48 installe Tailscale.
- Le Wi-Fi est la seule liaison active. Une coupure Wi-Fi coupe tous les
  clients distants. L'Ethernet I225-V est disponible si une liaison filaire
  est voulue.

## 8. Synthèse pour les tickets suivants

| Ticket | Action issue de cette fiche |
|---|---|
| T-04 | Ajouter `HttpServer` à `find_package` et `Qt6::HttpServer` aux librairies liées dans `CMakeLists.txt`. API dans le processus EXO. |
| T-05 | Mettre le port local `8642` dans `config/api/api.json`. |
| T-11 | Tâche du Planificateur de tâches `EXO` (cœur + API), Caddy sur 443, règle de pare-feu 443, résolution de `exo.hal9000.local`. |
| T-28 | Tâche `go2rtc` sur 1984 et 8555 (8554 optionnel) et confirmation du port UDP 8555. |
| T-48 | Installer Tailscale, vérifier l'absence de redirection de port sur la box (SC-07). |

## 9. Validation T-01

- Fiche complète : OS, Qt 6.9 et modules, ports, disques, carte vidéo, réseau.
- Ports prévus confirmés libres le 2026-12-21 : 8642, 443, 80, 1984,
  8555 (TCP), 8554.
- Réserve : le port UDP 8555 n'a pas d'écouteur, mais aucun test d'écoute
  UDP n'a été fait. Ce point est affecté à T-28.
