# Accès distant à l'API EXO v1 — Tailscale (T-48)

Ce document décrit l'accès distant à l'API EXO v1 depuis Tailscale. Il
complète `docs/architecture/api-exploitation.md` (installation locale, tâches
Windows et Caddy). Les contrats sont dans
`docs/architecture/api-v1-openapi.yaml` et
`docs/architecture/api-v1-websocket.md`.

## 1. Vue d'ensemble

```text
Client distant (téléphone, PC, Pi)
  |  Tailscale (tunnel WireGuard chiffré)
  v
HAL9000 — interface Tailscale 100.117.111.30
  |  Caddy HTTPS 443 (certificat local Caddy, noms exo.hal9000.local
  |  et hal9000.tail8691de.ts.net)
  v
API EXO v1 127.0.0.1:8642 (loopback uniquement)
```

- L'accès local reste `https://exo.hal9000.local`. Il fonctionne sans
  Internet et sans Tailscale.
- L'accès distant utilise Tailscale : aucun port n'est redirigé sur la box
  (`SC-07`). L'API continue d'écouter seulement sur `127.0.0.1:8642`.
- Le nom distant est le nom MagicDNS de HAL9000 :
  `hal9000.tail8691de.ts.net`. Le suffixe de tailnet est
  `tail8691de.ts.net`.
- Aucun nom public n'est créé et aucun certificat public n'est demandé :
  Tailscale HTTPS Certificates reste désactivé. Caddy émet un certificat
  local (`tls internal`) pour les deux noms.

## 2. Composants installés sur HAL9000

| Composant | Valeur |
|---|---|
| Client Tailscale | 1.106.6, `C:/Program Files/Tailscale/tailscale.exe` |
| Service Windows | `Tailscale`, démarrage automatique, état `Running` |
| Mode sans session | `tailscale set --unattended` activé |
| Adresse Tailscale | `100.117.111.30` (IPv6 `fd7a:115c:a1e0::effd:6f1f`) |
| Nom MagicDNS | `hal9000.tail8691de.ts.net` |
| Caddy | tâche `Caddy`, `D:/EXO/deploy/caddy/Caddyfile`, port 443 |
| Certificat local | autorité interne Caddy ; racine publique dans `D:/EXO/cache/caddy/root.crt` |
| Script d'installation | `D:/EXO/deploy/hal9000/install-services.ps1` |

MagicDNS et l'acceptation DNS Tailscale sont actifs sur HAL9000. Le paquet
MSI officiel est signé par Tailscale Inc. Le script
`install-services.ps1` installe Tailscale s'il manque, vérifie le service,
active le mode unattended et affiche le nom MagicDNS (option
`-SkipTailscale` pour ignorer cette étape).

## 3. Installation et configuration de Tailscale sur HAL9000

### 3.1 Installation

Depuis PowerShell en administrateur :

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File D:\EXO\deploy\hal9000\install-services.ps1
```

Le script télécharge le MSI officiel
`https://pkgs.tailscale.com/stable/tailscale-setup-latest-amd64.msi`,
vérifie sa signature, l'installe en mode silencieux (`msiexec /qn`) et
vérifie le service Windows `Tailscale`.

Installation manuelle équivalente :

```powershell
Invoke-WebRequest -Uri 'https://pkgs.tailscale.com/stable/tailscale-setup-latest-amd64.msi' -OutFile "$env:TEMP\tailscale-setup.msi" -UseBasicParsing
Start-Process msiexec.exe -ArgumentList '/i', "$env:TEMP\tailscale-setup.msi", '/qn', '/norestart' -Wait
```

### 3.2 Connexion au compte Tailscale

1. Ouvrir une invite de commandes (ou l'icône Tailscale dans la zone de
   notification) et lancer :

   ```powershell
   tailscale up
   ```

2. Ouvrir le lien de connexion affiché et valider avec le compte Tailscale
   du propriétaire.
3. Vérifier l'état :

   ```powershell
   tailscale status
   # 100.117.111.30  hal9000  <compte>  windows  -
   tailscale ip -4
   # 100.117.111.30
   ```

Le service Windows démarre automatiquement au boot. Le mode unattended
(`tailscale set --unattended`) garde Tailscale actif même sans session
ouverte.

### 3.3 Points de configuration dans la console Tailscale

- **MagicDNS** : activé (défaut). Vérifier dans
  `https://console.tailscale.com/admin/dns` que MagicDNS est actif et que
  le suffixe du tailnet est `tail8691de.ts.net`.
- **Expiration de clé** : recommandé pour un serveur. Dans
  `https://console.tailscale.com/admin/machines`, ouvrir HAL9000 et choisir
  « Disable key expiry ». Sans cette étape, la clé expire le 2027-06-21 et
  une reconnexion manuelle sera nécessaire.
- **HTTPS Certificates** : laisser désactivé. Caddy fournit le certificat
  local et aucun nom public n'est publié.
- **Contrôle d'accès (ACL)** : limiter l'accès au tailnet aux appareils
  personnels. Ne partager HAL9000 avec aucun autre utilisateur.

### 3.4 Mise à jour et retour arrière

- Mise à jour : télécharger le MSI officiel et relancer la même commande
  `msiexec`, ou activer `tailscale set --auto-update`.
- Déconnexion : `tailscale logout`.
- Désinstallation : `msiexec /x` sur le paquet Tailscale, ou Paramètres
  Windows → Applications.

## 4. Configuration Caddy pour l'accès distant

Le fichier `D:/EXO/deploy/caddy/Caddyfile` sert les deux noms dans le même
bloc HTTPS. Il sert la PWA compilée dans `D:/EXO/web/dist` et passe `/api/*`
et `/health/*` à l'API sur `127.0.0.1:8642` :

```caddyfile
http://exo.hal9000.local {
	redir https://exo.hal9000.local{uri} 308
}

http://hal9000.tail8691de.ts.net {
	redir https://hal9000.tail8691de.ts.net{uri} 308
}

https://exo.hal9000.local, https://hal9000.tail8691de.ts.net {
	tls internal

	header {
		X-Content-Type-Options "nosniff"
		Referrer-Policy "no-referrer"
	}

	@backend path /api/* /health/*
	handle @backend {
		reverse_proxy 127.0.0.1:8642 {
			header_up X-Real-IP {remote_host}
		}
	}

	handle {
		root * D:/EXO/web/dist
		header Cache-Control "no-cache"
		try_files {path} /index.html
		file_server
	}
}
```

- `tls internal` émet un certificat local pour les deux noms. Le client doit
  faire confiance à `D:/EXO/cache/caddy/root.crt` (section 5).
- La redirection HTTP garde le nom demandé : `http://hal9000.tail8691de.ts.net/...`
  redirige vers `https://hal9000.tail8691de.ts.net/...` (pas vers le nom
  local).
- Les chemins `/api/*` et `/health/*` vont vers `127.0.0.1:8642`. Les
  chemins `/webrtc/stream_*` (signalisation WebRTC des sessions caméra) vont
  vers go2rtc sur `127.0.0.1:1984`, avec réécriture vers
  `/api/webrtc?src=stream_*` ; seuls les noms opaques `stream_...` sont
  acceptés. Les autres chemins servent les fichiers de `D:/EXO/web/dist`
  (repli sur `index.html` pour la PWA) avec `Cache-Control: no-cache` pour
  que le service worker voie vite les mises à jour. Caddy écoute sur 443 et
  80 (réseau local et interface Tailscale).
- Les réponses portent `X-Content-Type-Options: nosniff` et
  `Referrer-Policy: no-referrer`.
- Le script `install-services.ps1` reconstruit et vérifie `D:/EXO/web/dist`
  (`npm ci` si besoin, puis `npm run build`) avant de valider Caddy. Après un
  changement manuel du code de la PWA, lancer aussi `npm run build` dans
  `D:/EXO/web`.
- Si le nom de machine Tailscale ou le tailnet change, remplacer
  `hal9000.tail8691de.ts.net` dans les trois blocs (deux blocs HTTP et le
  bloc HTTPS), puis recharger Caddy. Le script d'installation avertit si le
  Caddyfile ne contient pas le nom MagicDNS courant.

Validation et rechargement :

```powershell
& 'C:\Program Files\Caddy\caddy.exe' validate --config 'D:\EXO\deploy\caddy\Caddyfile' --adapter caddyfile
& 'C:\Program Files\Caddy\caddy.exe' reload --config 'D:\EXO\deploy\caddy\Caddyfile' --adapter caddyfile
```

En cas d'échec du rechargement : `schtasks /End /TN Caddy` (la tâche est
relancée chaque minute), puis vérifier les journaux dans `D:/EXO/logs/caddy/`.

## 5. Clients distants

### 5.1 Connexion Tailscale

1. Installer l'application Tailscale sur le client (Android, iOS, Windows,
   macOS, Linux, Raspberry Pi OS).
2. Se connecter avec le même compte Tailscale (même tailnet).
3. Vérifier que le client voit HAL9000 :

   ```text
   tailscale status
   tailscale ping hal9000.tail8691de.ts.net
   ```

4. Ouvrir `https://hal9000.tail8691de.ts.net/health/ready`. La réponse doit
   être HTTP `200` avec `"ready": true` dans le corps JSON.

MagicDNS résout `hal9000.tail8691de.ts.net` vers `100.117.111.30` sur tous
les appareils du tailnet. Aucun fichier hosts n'est nécessaire pour le nom
Tailscale.

### 5.2 Confiance dans le certificat local Caddy

Le certificat est signé par l'autorité interne Caddy. Installer la racine
publique `D:/EXO/cache/caddy/root.crt` sur chaque client, une seule fois :

| Client | Installation de la racine |
|---|---|
| Windows | double-clic sur `root.crt` → Installer le certificat → Autorités de certification racines de confiance, ou `certutil -addstore -f Root root.crt` |
| Linux / Raspberry Pi | copier dans `/usr/local/share/ca-certificates/exo-caddy.crt` puis `sudo update-ca-certificates` |
| Android | Paramètres → Sécurité → Chiffrement et identifiants → Installer un certificat → Certificat CA, puis choisir `root.crt` |
| iOS / iPadOS | installer le profil `root.crt`, puis Réglages → Général → Informations → Paramètres de confiance des certificats → activer la confiance complète |

Ne jamais désactiver la vérification TLS. Si le certificat n'est pas accepté,
le navigateur affiche un avertissement et le client doit refuser la
connexion.

Note : `curl.exe` Windows (Schannel) demande la vérification de révocation.
Utiliser `curl.exe --ssl-no-revoke` ou `Invoke-WebRequest`. Le `curl.exe` de
Git Bash utilise son propre magasin CA et non celui de Windows.

### 5.3 Adresses à utiliser

| Contexte | URL |
|---|---|
| Réseau local, Tailscale inactif | `https://exo.hal9000.local` |
| Réseau local, Tailscale actif | `https://exo.hal9000.local` ou `https://hal9000.tail8691de.ts.net` |
| Réseau mobile, Wi-Fi coupé | `https://hal9000.tail8691de.ts.net` |

Le contrat vidéo (`playUrl`) utilise encore `proxy.publicUrl`
(`https://exo.hal9000.local`). La lecture vidéo à distance (candidat WebRTC
go2rtc sur l'IP Tailscale et cohérence du nom) doit être vérifiée dans la
campagne T-49.

## 6. Trousseau d'appairage

Chaque client reçoit son propre jeton d'appareil. Le jeton en clair est
montré une seule fois ; HAL9000 ne garde que son empreinte SHA-256.

### 6.1 Créer le premier jeton d'administration

Si `config/api/tokens.json` n'existe pas, ou ne contient aucun jeton
`administration` actif, créer le premier jeton avec l'outil local :

```powershell
cd D:\EXO
.\.venv\Scripts\python.exe tools\api\create_admin_token.py
```

L'outil génère un jeton opaque `exo_...` (256 bits) et n'écrit que son
empreinte SHA-256 dans `config/api/tokens.json`, au format attendu par
`TokenStore`. Le jeton en clair est affiché une seule fois. Le copier dans un
stockage sûr ; ne jamais l'écrire dans un fichier, un journal ou Git.

Options : `--name "Administration HAL9000"` (nom de l'appareil),
`--tokens-file <chemin>` (autre fichier), `--force` (ajouter un jeton même si
un jeton `administration` actif existe déjà). Si un jeton actif existe,
l'outil refuse sans `--force` et indique son `tokenId`.

L'API lit le fichier des jetons à son démarrage. Après la création,
redémarrer EXO puis attendre que le service soit prêt :

```powershell
schtasks /End /TN EXO
Invoke-WebRequest -UseBasicParsing https://exo.hal9000.local/health/ready
```

Vérifier ensuite le jeton : `GET /api/v1/tokens` avec l'en-tête
`Authorization: Bearer <jeton>` répond `200` et liste le jeton créé.

### 6.2 Créer un code d'appairage (sur HAL9000, jeton administration)

```powershell
$adminToken = '<jeton administration existant>'
$body = @{ role = 'pilotage'; deviceNameHint = 'Telephone' } | ConvertTo-Json
Invoke-RestMethod -Method Post `
  -Uri 'https://exo.hal9000.local/api/v1/pairing-codes' `
  -Headers @{ Authorization = "Bearer $adminToken" } `
  -ContentType 'application/json' -Body $body
```

Réponse `201` : `code` à 6 chiffres, `role`, `expiresAt` (5 minutes). Le code
est à usage unique. 5 échecs en 5 minutes bloquent l'appairage (`429`).
Rôles possibles : `lecture`, `pilotage`, `administration`.

### 6.3 Appairer un client (sur le client distant)

```powershell
$pair = @{ code = '123456'; deviceName = 'Telephone'; deviceType = 'mobile' } | ConvertTo-Json
$response = Invoke-RestMethod -Method Post `
  -Uri 'https://hal9000.tail8691de.ts.net/api/v1/pair' `
  -ContentType 'application/json' -Body $pair
```

`deviceType` vaut `mobile`, `desktop` ou `panel`. La réponse `201` contient
`tokenId` et `token` (jeton en clair, affiché une seule fois).

### 6.4 Stockage du jeton sur le client

Le jeton ne va jamais dans une URL, un journal, un fichier Git ou un message.
Il est rangé dans le stockage protégé du système :

| Client | Stockage recommandé |
|---|---|
| Application native Windows | Gestionnaire d'informations d'identification Windows (DPAPI/Credential Manager) |
| Android | Keystore Android / stockage chiffré de l'application |
| iOS / iPadOS | Trousseau (Keychain) |
| Linux / Raspberry Pi | Secret Service (GNOME Keyring) ou fichier `chmod 600` hors dépôt |
| PWA (T-39) | Coffre du navigateur prévu par le client web ; jamais `localStorage` non chiffré |

Le client présente ensuite le jeton dans l'en-tête
`Authorization: Bearer <jeton>`. Un changement de rôle ou une révocation
coupe les sessions WebSocket avec le code `4401`.

### 6.5 Révoquer un appareil

Depuis un jeton `administration` :

```powershell
# Lister les appareils (aucun jeton en clair n'est renvoyé)
Invoke-RestMethod -Uri 'https://exo.hal9000.local/api/v1/tokens' `
  -Headers @{ Authorization = "Bearer $adminToken" }

# Révoquer un appareil
Invoke-RestMethod -Method Delete -Uri 'https://exo.hal9000.local/api/v1/tokens/<tokenId>' `
  -Headers @{ Authorization = "Bearer $adminToken" }
```

La révocation renvoie `204` et coupe l'accès immédiatement (`401` en HTTP,
`4401` en WebSocket). En cas de perte d'un téléphone : révoquer son jeton,
puis supprimer l'appareil du tailnet dans la console Tailscale.

## 7. Ports, pare-feu et vérification SC-07

| Port | Écoute | Utilisation | Accès distant |
|---|---|---|---|
| 8642 | `127.0.0.1` | API EXO v1 | interdit (loopback seulement) |
| 443 | Caddy (toutes interfaces) | HTTPS local et Tailscale | via Tailscale uniquement, aucun port redirigé sur la box |
| 80 | Caddy | redirection HTTP → HTTPS | même règle |
| 1984, 8554 | `127.0.0.1` | go2rtc API et RTSP | interdit |
| 8555 | go2rtc | WebRTC TCP/UDP | Tailscale ou réseau local ; à valider en T-49 |

- Tailscale établit le tunnel par une connexion sortante ; aucune redirection
  de port ni règle entrante WAN n'est créée sur la box.
- Le script d'installation restreint les règles Windows `EXO - Caddy HTTPS 443`
  et `go2rtc` aux adresses `LocalSubnet` et `100.64.0.0/10` (Tailscale). Ne pas
  créer de règle WAN/DMZ sur la box.
- Vérifier dans l'interface de la box (192.168.1.1) que la section NAT /
  redirection de ports / DMZ / UPnP ne contient aucune redirection vers
  HAL9000 (443, 80, 8642, 8555).

Vérifications :

```powershell
tailscale status
tailscale ip -4
Resolve-DnsName hal9000.tail8691de.ts.net
Invoke-WebRequest https://hal9000.tail8691de.ts.net/health/ready -UseBasicParsing
Get-NetTCPConnection -LocalPort 8642 -State Listen | Format-Table LocalAddress,LocalPort,OwningProcess
```

Depuis un téléphone en 4G/5G, Wi-Fi coupé : avec Tailscale activé,
`https://hal9000.tail8691de.ts.net/health/ready` répond `200`. Sans
Tailscale, la même adresse échoue. Depuis Internet, aucun port de HAL9000
(443, 80, 8642, 8555) ne répond.

## 8. Diagnostic et dépannage

| Symptôme | Cause probable | Action |
|---|---|---|
| `Logged out` ou `NeedsLogin` | Session Tailscale non ouverte | `tailscale up` puis valider le lien |
| `tailscale status` ne voit pas HAL9000 | Client sur un autre tailnet ou hors ligne | Même compte/tailnet, vérifier `tailscale ping` |
| Nom MagicDNS introuvable | MagicDNS désactivé ou DNS Tailscale refusé | Console Tailscale → DNS ; `tailscale set --accept-dns=true` |
| Erreur TLS sur le client | Racine Caddy non installée ou nom absent du Caddyfile | Installer `root.crt`, vérifier le Caddyfile et le recharger |
| `502` / `503` | EXO ou le cœur n'est pas prêt | Vérifier la tâche `EXO` et `https://exo.hal9000.local/health/ready` |
| Connexion Tailscale coupée après plusieurs mois | Clé expirée | Console Tailscale → Machines → HAL9000 → Disable key expiry, puis reconnexion |
| Plus rien ne répond | Wi-Fi de HAL9000 coupé (seule liaison active) | Rétablir le Wi-Fi ; envisager l'Ethernet I225-V |

Journaux : `D:/EXO/logs/caddy/access.log` et `caddy.log` ; le paramètre
`ticket` des WebSockets est supprimé des journaux d'accès et d'erreur Caddy ; event log Windows
du service `Tailscale` ; `tailscale status --json` pour l'état détaillé.

## 9. Validation T-48 sur HAL9000

| Point | État |
|---|---|
| Tailscale 1.106.6 installé, signature Valide | OK |
| Service Windows `Tailscale` Running, démarrage automatique, unattended | OK |
| Connecté, `BackendState=Running`, IP `100.117.111.30` | OK |
| MagicDNS `hal9000.tail8691de.ts.net` → `100.117.111.30` | OK |
| Caddyfile valide, `tls internal` pour les deux noms | OK |
| `https://exo.hal9000.local/health/ready` → 200 | OK |
| `https://exo.hal9000.local/` : PWA servie par Caddy (`web/dist`), proxy `/api` et `/health` | OK |
| Appairage dans Chrome sur `https://exo.hal9000.local/`, coffre chiffré, révocation et retour à l'appairage | OK |
| `https://hal9000.tail8691de.ts.net/health/ready` → 200 (certificat local Caddy) | OK |
| Redirection HTTP → HTTPS conservant le nom | OK |
| API 8642 en écoute sur `127.0.0.1` seulement | OK |
| Premier jeton d'administration créé avec `tools/api/create_admin_token.py` et chargé par l'API (`GET /api/v1/tokens` → 200) | OK |
| Appairage de bout en bout via `https://hal9000.tail8691de.ts.net` : code, jeton `mobile` rôle `lecture`, essai `/api/v1/info`, révocation du jeton de test | OK |
| Accès distant depuis un smartphone et un Mac mini via Tailscale + racine Caddy + appairage (interface EXO) | OK |
| Clé Tailscale : expiration désactivée | à faire dans la console Tailscale |
| Aucune redirection de port sur la box (SC-07) | à vérifier sur la box et depuis le réseau mobile |

Points restants pour clôturer T-48 :
- Désactiver l'expiration de la clé Tailscale de HAL9000 dans la console
  Tailscale (`https://console.tailscale.com/admin/machines`, Machine HAL9000,
  « Disable key expiry »).
- Contrôler la box (192.168.1.1) : aucune redirection de port ni DMZ vers
  HAL9000 (`SC-07`). Vérifier aussi depuis le réseau mobile, sans Tailscale,
  qu'aucun port de HAL9000 ne répond.
