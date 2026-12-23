#Requires -Version 5.1
<#
    install-services.ps1 - Installation T-11/T-28 sur HAL9000 (Windows 11).

    Installe :
      - la tache planifiee "EXO" (coeur + API dans RaspberryAssistant.exe) ;
      - le proxy TLS local Caddy (tache planifiee "Caddy", port 443) ;
      - la passerelle video locale go2rtc (tache planifiee "go2rtc",
        modele deploy/hal9000/go2rtc.yaml copie vers cache/go2rtc/go2rtc.yaml,
        API 1984, RTSP local 8554, WebRTC 8555) ;
      - l'entree hosts exo.hal9000.local -> 127.0.0.1 ;
      - les regles de pare-feu entrantes TCP 443, TCP 8555 et UDP 8555 ;
      - l'approbation du certificat racine local Caddy (caddy trust) ;
      - Tailscale (T-48) : installation du client VPN et verification du
        service Windows, sans ouvrir de port sur la box.

    A lancer dans PowerShell en administrateur :
      powershell.exe -NoProfile -ExecutionPolicy Bypass -File D:\EXO\deploy\hal9000\install-services.ps1

    Le script ne modifie pas config/api/api.json, deploy/hal9000/go2rtc.yaml
    ni les services Python (dont le service camera). La configuration vivante
    de go2rtc reste dans cache/go2rtc/go2rtc.yaml, hors Git.

    Option -FirewallOnly : cree uniquement les regles de pare-feu manquantes.
    Ne lit ni ne modifie hosts, taches, services ou regles existantes.
#>
[CmdletBinding()]
param(
    [string]$RepoRoot = 'D:\EXO',
    [string]$ExePath = 'D:\EXO\build\Release\RaspberryAssistant.exe',
    [string]$CaddyConfig = 'D:\EXO\deploy\caddy\Caddyfile',
    [string]$TaskXml = 'D:\EXO\deploy\hal9000\exo-core.task.xml',
    [string]$CaddyDir = 'C:\Program Files\Caddy',
    [string]$CaddySource = '',
    [string]$CaddyDownloadUrl = 'https://caddyserver.com/api/download?os=windows&arch=amd64',
    [string]$Go2rtcConfigTemplate = 'D:\EXO\deploy\hal9000\go2rtc.yaml',
    [string]$Go2rtcConfig = 'D:\EXO\cache\go2rtc\go2rtc.yaml',
    [string]$Go2rtcTaskXml = 'D:\EXO\deploy\hal9000\go2rtc.task.xml',
    [string]$Go2rtcDir = 'C:\Program Files\go2rtc',
    [string]$Go2rtcSource = '',
    [string]$Go2rtcDownloadUrl = 'https://github.com/AlexxIT/go2rtc/releases/download/v1.9.13/go2rtc_win64.zip',
    [string]$TaskNameExo = 'EXO',
    [string]$TaskNameCaddy = 'Caddy',
    [string]$TaskNameGo2rtc = 'go2rtc',
    [string]$HostsIp = '127.0.0.1',
    [string]$TailscaleInstallUrl = 'https://pkgs.tailscale.com/stable/tailscale-setup-latest-amd64.msi',
    [string]$TailscaleMsiSource = '',
    [switch]$SkipFirewall,
    [switch]$FirewallOnly,
    [switch]$SkipHosts,
    [switch]$SkipTailscale,
    [switch]$SkipTrust,
    [switch]$SkipStart,
    [int]$WaitReadySeconds = 60
)

$ErrorActionPreference = 'Stop'

function Write-Step {
    param([string]$Message)
    Write-Host "[install] $Message"
}

function Ensure-Tailscale {
    $exe = 'C:\Program Files\Tailscale\tailscale.exe'
    if (-not (Test-Path -LiteralPath $exe)) {
        $msi = ''
        if ($TailscaleMsiSource) {
            if (-not (Test-Path -LiteralPath $TailscaleMsiSource)) {
                throw "Paquet Tailscale introuvable : $TailscaleMsiSource"
            }
            $msi = $TailscaleMsiSource
        } else {
            $dir = Join-Path $env:TEMP 'exo-tailscale'
            New-Item -ItemType Directory -Path $dir -Force | Out-Null
            $msi = Join-Path $dir 'tailscale-setup.msi'
            Write-Step "Tailscale : telechargement du paquet officiel ($TailscaleInstallUrl)."
            Invoke-WebRequest -Uri $TailscaleInstallUrl -OutFile $msi -UseBasicParsing
        }
        $sig = Get-AuthenticodeSignature -LiteralPath $msi
        if ($sig.Status -ne 'Valid') {
            throw "Signature du paquet Tailscale invalide ($($sig.Status))."
        }
        Write-Step 'Tailscale : installation silencieuse (msiexec).'
        $log = Join-Path $env:TEMP 'exo-tailscale-install.log'
        $proc = Start-Process msiexec.exe -ArgumentList @('/i', "`"$msi`"", '/qn', '/norestart', '/L*v', "`"$log`"") -Wait -PassThru
        if ($proc.ExitCode -ne 0 -and $proc.ExitCode -ne 3010) {
            throw "Installation Tailscale impossible (code $($proc.ExitCode)). Journal : $log"
        }
        for ($i = 0; $i -lt 30 -and -not (Test-Path -LiteralPath $exe); $i++) {
            Start-Sleep -Seconds 1
        }
        if (-not (Test-Path -LiteralPath $exe)) {
            throw "tailscale.exe introuvable apres installation : $exe"
        }
        if (-not $TailscaleMsiSource) {
            Remove-Item -LiteralPath $msi -Force -ErrorAction SilentlyContinue
        }
    } else {
        Write-Step "Tailscale : binaire deja present ($exe)."
    }

    $svc = Get-Service -Name 'Tailscale' -ErrorAction SilentlyContinue
    if (-not $svc) {
        throw 'Service Windows Tailscale introuvable.'
    }
    if ($svc.StartType -ne 'Automatic') {
        Set-Service -Name 'Tailscale' -StartupType Automatic
    }
    if ($svc.Status -ne 'Running') {
        Start-Service -Name 'Tailscale'
    }
    Write-Step 'Tailscale : service Windows actif (demarrage automatique).'

    # Mode unattended : Tailscale reste connecte sans session utilisateur.
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $exe set --unattended 2>&1 | Out-Null
        $json = (& $exe status --json 2>$null | Out-String)
    } finally {
        $ErrorActionPreference = $previousPreference
    }
    $state = $null
    try { $state = $json | ConvertFrom-Json } catch { $state = $null }
    if (-not $state) {
        Write-Warning 'Tailscale : etat illisible (tailscale status --json).'
        return ''
    }
    $dnsName = ($state.Self.DNSName -as [string]).TrimEnd('.')
    if ($state.BackendState -eq 'Running') {
        $ips = @($state.Self.TailscaleIPs) -join ', '
        Write-Step "Tailscale : connecte (IP $ips)."
        if ($dnsName) {
            Write-Step "Tailscale : nom MagicDNS = $dnsName"
        } else {
            Write-Warning 'Tailscale : nom MagicDNS absent (MagicDNS desactive ?).'
        }
    } else {
        Write-Warning "Tailscale : etat '$($state.BackendState)'. Connexion requise : ouvrir le lien affiche par 'tailscale up' ou l'icone Tailscale."
    }
    return $dnsName
}

function Assert-Admin {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw 'Droits administrateur requis. Ouvrir PowerShell en administrateur.'
    }
}

function Ensure-FirewallRules {
    $rules = @(
        @{ Name = 'EXO - Caddy HTTPS 443'; Protocol = 'TCP'; LocalPort = 443; Description = 'Proxy TLS local EXO (https://exo.hal9000.local)' },
        @{ Name = 'EXO - go2rtc WebRTC 8555 TCP'; Protocol = 'TCP'; LocalPort = 8555; Description = 'Passerelle video locale EXO (go2rtc WebRTC TCP 8555)' },
        @{ Name = 'EXO - go2rtc WebRTC 8555 UDP'; Protocol = 'UDP'; LocalPort = 8555; Description = 'Passerelle video locale EXO (go2rtc WebRTC UDP 8555)' }
    )
    foreach ($rule in $rules) {
        $existing = Get-NetFirewallRule -DisplayName $rule.Name -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($existing) {
            Write-Step "Pare-feu : regle '$($rule.Name)' deja presente (non modifiee)."
            continue
        }
        New-NetFirewallRule -DisplayName $rule.Name -Direction Inbound -Action Allow `
            -Protocol $rule.Protocol -LocalPort $rule.LocalPort -Profile Any `
            -Description $rule.Description | Out-Null
        Write-Step "Pare-feu : regle entrante $($rule.Protocol) $($rule.LocalPort) '$($rule.Name)' creee."
    }
}

function Register-XmlTask {
    param(
        [string]$Name,
        [string]$XmlContent,
        [string]$TempPrefix
    )
    # Le Planificateur attend un XML Unicode : on remplace la declaration.
    $xml = [regex]::Replace($XmlContent, '^<\?xml[^>]*\?>', '<?xml version="1.0" encoding="UTF-16"?>')
    $tempFile = Join-Path $env:TEMP ($TempPrefix + '-' + [Guid]::NewGuid().ToString('N') + '.xml')
    Set-Content -Path $tempFile -Value $xml -Encoding Unicode
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        # La tache peut ne pas exister : on ignore l'erreur de schtasks /End.
        & schtasks.exe /End /TN $Name 2>&1 | Out-Null
        Start-Sleep -Milliseconds 500
        $createOutput = & schtasks.exe /Create /TN $Name /XML $tempFile /F 2>&1
        $createCode = $LASTEXITCODE
        if ($createCode -ne 0) {
            throw "Creation de la tache $Name impossible (schtasks code $createCode) : $createOutput"
        }
    } finally {
        $ErrorActionPreference = $previousPreference
        Remove-Item -Path $tempFile -Force -ErrorAction SilentlyContinue
    }
}

function Get-ExoTaskXml {
    param([string]$User, [string]$Executable, [string]$Root)
    if (-not (Test-Path -LiteralPath $TaskXml)) {
        throw "Modele de tache introuvable : $TaskXml"
    }
    $raw = Get-Content -Path $TaskXml -Raw
    $safeUser = [System.Security.SecurityElement]::Escape($User)
    $safeExe = [System.Security.SecurityElement]::Escape($Executable)
    $safeRoot = [System.Security.SecurityElement]::Escape($Root)
    return $raw.Replace('__EXO_USER__', $safeUser).Replace('__EXO_EXE__', $safeExe).Replace('__EXO_REPO__', $safeRoot)
}

function Get-CaddyTaskXml {
    param([string]$User, [string]$CaddyExe, [string]$ConfigPath, [string]$Root)
    $safeUser = [System.Security.SecurityElement]::Escape($User)
    $safeExe = [System.Security.SecurityElement]::Escape($CaddyExe)
    $safeConfig = [System.Security.SecurityElement]::Escape($ConfigPath)
    $safeRoot = [System.Security.SecurityElement]::Escape($Root)
    return @"
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo>
    <Date>2026-12-21T00:00:00</Date>
    <Author>EXO</Author>
    <Description>Proxy TLS local EXO (Caddy) pour https://exo.hal9000.local. Relance automatique.</Description>
    <URI>\$TaskNameCaddy</URI>
  </RegistrationInfo>
  <Triggers>
    <LogonTrigger>
      <Enabled>true</Enabled>
      <UserId>$safeUser</UserId>
      <Delay>PT10S</Delay>
    </LogonTrigger>
    <TimeTrigger>
      <Enabled>true</Enabled>
      <StartBoundary>2026-12-21T00:00:00</StartBoundary>
      <Repetition>
        <Interval>PT1M</Interval>
        <StopAtDurationEnd>false</StopAtDurationEnd>
      </Repetition>
    </TimeTrigger>
  </Triggers>
  <Principals>
    <Principal id="Author">
      <UserId>$safeUser</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>LeastPrivilege</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <AllowHardTerminate>true</AllowHardTerminate>
    <StartWhenAvailable>true</StartWhenAvailable>
    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>
    <IdleSettings>
      <StopOnIdleEnd>false</StopOnIdleEnd>
      <RestartOnIdle>false</RestartOnIdle>
    </IdleSettings>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Enabled>true</Enabled>
    <Hidden>true</Hidden>
    <RunOnlyIfIdle>false</RunOnlyIfIdle>
    <WakeToRun>false</WakeToRun>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Priority>7</Priority>
    <RestartOnFailure>
      <Interval>PT1M</Interval>
      <Count>999</Count>
    </RestartOnFailure>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>$safeExe</Command>
      <Arguments>run --config &quot;$safeConfig&quot; --adapter caddyfile</Arguments>
      <WorkingDirectory>$safeRoot</WorkingDirectory>
    </Exec>
  </Actions>
</Task>
"@
}

function Get-Go2rtcTaskXml {
    param([string]$User, [string]$Executable, [string]$ConfigPath, [string]$Root)
    if (-not (Test-Path -LiteralPath $Go2rtcTaskXml)) {
        throw "Modele de tache introuvable : $Go2rtcTaskXml"
    }
    $raw = Get-Content -Path $Go2rtcTaskXml -Raw
    $safeUser = [System.Security.SecurityElement]::Escape($User)
    $safeExe = [System.Security.SecurityElement]::Escape($Executable)
    $safeConfig = [System.Security.SecurityElement]::Escape($ConfigPath)
    $safeRoot = [System.Security.SecurityElement]::Escape($Root)
    $xml = $raw.Replace('__EXO_USER__', $safeUser).Replace('__GO2RTC_EXE__', $safeExe).Replace('__GO2RTC_CONFIG__', $safeConfig).Replace('__EXO_REPO__', $safeRoot)
    if ($xml -match '__[A-Z0-9_]+__') {
        throw "Placeholder non remplace dans le modele de tache go2rtc : $Go2rtcTaskXml"
    }
    return $xml
}

Assert-Admin

if ($FirewallOnly -and $SkipFirewall) {
    throw 'Options incompatibles : -FirewallOnly et -SkipFirewall.'
}
if ($FirewallOnly) {
    Ensure-FirewallRules
    Write-Step 'Mode pare-feu uniquement : termine. Aucun service ni regle existante modifie.'
    exit 0
}

if (-not (Test-Path -LiteralPath $ExePath)) {
    throw "Binaire EXO introuvable : $ExePath (compiler la cible Release RaspberryAssistant)."
}
if (-not (Test-Path -LiteralPath $CaddyConfig)) {
    throw "Caddyfile introuvable : $CaddyConfig"
}
if (-not (Test-Path -LiteralPath $Go2rtcConfigTemplate)) {
    throw "Modele de configuration go2rtc introuvable : $Go2rtcConfigTemplate"
}
if (-not (Test-Path -LiteralPath $Go2rtcTaskXml)) {
    throw "Modele de tache go2rtc introuvable : $Go2rtcTaskXml"
}
$go2rtcYaml = Get-Content -Path $Go2rtcConfigTemplate -Raw
if ($go2rtcYaml -match '(?m)^\s*streams:\s*\{\s*\}\s*$') {
    throw "Configuration go2rtc invalide : remplacer 'streams: {}' par 'streams:' dans $Go2rtcConfigTemplate (go2rtc 1.9.13 refuse PUT /api/streams sinon)."
}
$configApi = Join-Path $RepoRoot 'config\api\api.json'
if (-not (Test-Path -LiteralPath $configApi)) {
    throw "Configuration API introuvable : $configApi"
}

$currentUser = "$env:USERDOMAIN\$env:USERNAME"
Write-Step "Utilisateur des taches : $currentUser"

foreach ($dir in @(
    (Join-Path $RepoRoot 'logs'),
    (Join-Path $RepoRoot 'logs\audit'),
    (Join-Path $RepoRoot 'logs\caddy'),
    (Join-Path $RepoRoot 'cache\api'),
    (Join-Path $RepoRoot 'cache\caddy'),
    (Join-Path $RepoRoot 'cache\go2rtc')
)) {
    if (-not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
}

# 0. Tailscale (T-48) : installation, service Windows, nom MagicDNS.
$tailscaleDnsName = ''
if (-not $SkipTailscale) {
    $tailscaleDnsName = Ensure-Tailscale
} else {
    Write-Step 'Tailscale : ignore (-SkipTailscale).'
}

# 1. Resolution locale de exo.hal9000.local.
if (-not $SkipHosts) {
    $hostsPath = Join-Path $env:SystemRoot 'System32\drivers\etc\hosts'
    $content = ''
    if (Test-Path -LiteralPath $hostsPath) {
        $content = Get-Content -Path $hostsPath -Raw -ErrorAction SilentlyContinue
        if ($null -eq $content) { $content = '' }
    }
    if ($content -notmatch '(?im)^\s*[^\s#]+\s+[^\r\n]*\bexo\.hal9000\.local\b') {
        if ($content.Length -gt 0 -and -not $content.EndsWith("`n")) {
            $content += "`r`n"
        }
        $content += "$HostsIp`texo.hal9000.local`r`n"
        Set-Content -Path $hostsPath -Value $content -Encoding ASCII -NoNewline
        Write-Step "Hosts : $HostsIp exo.hal9000.local ajoute."
    } else {
        Write-Step 'Hosts : entree exo.hal9000.local deja presente.'
    }
} else {
    Write-Step 'Hosts : ignore (-SkipHosts).'
}

# 2. Regles de pare-feu entrantes : TCP 443 (Caddy), TCP/UDP 8555 (go2rtc).
if (-not $SkipFirewall) {
    Ensure-FirewallRules
} else {
    Write-Step 'Pare-feu : ignore (-SkipFirewall).'
}

# 3. Installation de Caddy.
$caddyExe = Join-Path $CaddyDir 'caddy.exe'
if (-not (Test-Path -LiteralPath $caddyExe)) {
    New-Item -ItemType Directory -Path $CaddyDir -Force | Out-Null
    if ($CaddySource -and (Test-Path -LiteralPath $CaddySource)) {
        Write-Step "Caddy : copie depuis $CaddySource."
        Copy-Item -LiteralPath $CaddySource -Destination $caddyExe -Force
    } else {
        Write-Step 'Caddy : telechargement du binaire officiel Windows amd64.'
        $download = Join-Path $env:TEMP ('exo-caddy-' + [Guid]::NewGuid().ToString('N') + '.exe')
        try {
            Invoke-WebRequest -Uri $CaddyDownloadUrl -OutFile $download -UseBasicParsing
            Copy-Item -LiteralPath $download -Destination $caddyExe -Force
        } finally {
            Remove-Item -LiteralPath $download -Force -ErrorAction SilentlyContinue
        }
    }
} else {
    Write-Step "Caddy : binaire deja present ($caddyExe)."
}
$caddyVersion = (& $caddyExe version 2>&1 | Out-String).Trim()
if ($LASTEXITCODE -ne 0) {
    throw "Caddy inutilisable : $caddyExe ($caddyVersion)"
}
Write-Step "Caddy : $caddyVersion"

$previousPreference = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
try {
    & $caddyExe validate --config $CaddyConfig --adapter caddyfile 2>&1 | Out-Null
    $validateCode = $LASTEXITCODE
} finally {
    $ErrorActionPreference = $previousPreference
}
if ($validateCode -ne 0) {
    throw "Caddyfile invalide : $CaddyConfig"
}
Write-Step 'Caddyfile valide.'
if ($tailscaleDnsName) {
    if ((Get-Content -LiteralPath $CaddyConfig -Raw) -notmatch [regex]::Escape($tailscaleDnsName)) {
        Write-Warning "Caddyfile sans le nom MagicDNS Tailscale '$tailscaleDnsName' : HTTPS distant invalide."
    } else {
        Write-Step "Caddyfile : nom Tailscale present ($tailscaleDnsName)."
    }
}

# 4. Installation de go2rtc.
$go2rtcExe = Join-Path $Go2rtcDir 'go2rtc.exe'
if (-not (Test-Path -LiteralPath $go2rtcExe)) {
    New-Item -ItemType Directory -Path $Go2rtcDir -Force | Out-Null
    if ($Go2rtcSource -and (Test-Path -LiteralPath $Go2rtcSource)) {
        Write-Step "go2rtc : copie depuis $Go2rtcSource."
        Copy-Item -LiteralPath $Go2rtcSource -Destination $go2rtcExe -Force
    } else {
        Write-Step 'go2rtc : telechargement de l archive officielle Windows amd64.'
        $download = Join-Path $env:TEMP ('exo-go2rtc-' + [Guid]::NewGuid().ToString('N') + '.zip')
        $extractDir = Join-Path $env:TEMP ('exo-go2rtc-' + [Guid]::NewGuid().ToString('N'))
        try {
            Invoke-WebRequest -Uri $Go2rtcDownloadUrl -OutFile $download -UseBasicParsing
            New-Item -ItemType Directory -Path $extractDir -Force | Out-Null
            Expand-Archive -Path $download -DestinationPath $extractDir -Force
            $packagedExe = Get-ChildItem -Path $extractDir -Filter 'go2rtc.exe' -Recurse |
                Select-Object -First 1
            if (-not $packagedExe) {
                throw "Archive go2rtc sans go2rtc.exe : $Go2rtcDownloadUrl"
            }
            Copy-Item -LiteralPath $packagedExe.FullName -Destination $go2rtcExe -Force
        } finally {
            Remove-Item -LiteralPath $download -Force -ErrorAction SilentlyContinue
            Remove-Item -LiteralPath $extractDir -Recurse -Force -ErrorAction SilentlyContinue
        }
    }
} else {
    Write-Step "go2rtc : binaire deja present ($go2rtcExe)."
}
$previousPreference = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
$go2rtcVersion = (& $go2rtcExe -version 2>&1 | Out-String).Trim()
$go2rtcVersionCode = $LASTEXITCODE
$ErrorActionPreference = $previousPreference
if ($go2rtcVersionCode -ne 0) {
    throw "go2rtc inutilisable : $go2rtcExe ($go2rtcVersion)"
}
Write-Step "go2rtc : $go2rtcVersion"
if (-not (Test-Path -LiteralPath $Go2rtcConfig)) {
    New-Item -ItemType Directory -Path (Split-Path -Parent $Go2rtcConfig) -Force | Out-Null
    Copy-Item -LiteralPath $Go2rtcConfigTemplate -Destination $Go2rtcConfig -Force
    Write-Step "go2rtc : configuration initiale copiee vers $Go2rtcConfig."
} else {
    Write-Step "go2rtc : configuration d execution deja presente ($Go2rtcConfig)."
}
Write-Step "go2rtc configuration d execution : $Go2rtcConfig"

# 5. Enregistrement des taches planifiees EXO, Caddy et go2rtc.
$exoXml = Get-ExoTaskXml -User $currentUser -Executable $ExePath -Root $RepoRoot
Register-XmlTask -Name $TaskNameExo -XmlContent $exoXml -TempPrefix 'exo-task'
Write-Step "Tache '$TaskNameExo' enregistree."

$caddyXml = Get-CaddyTaskXml -User $currentUser -CaddyExe $caddyExe -ConfigPath $CaddyConfig -Root $RepoRoot
Register-XmlTask -Name $TaskNameCaddy -XmlContent $caddyXml -TempPrefix 'caddy-task'
Write-Step "Tache '$TaskNameCaddy' enregistree."

$go2rtcXml = Get-Go2rtcTaskXml -User $currentUser -Executable $go2rtcExe -ConfigPath $Go2rtcConfig -Root $RepoRoot
Register-XmlTask -Name $TaskNameGo2rtc -XmlContent $go2rtcXml -TempPrefix 'go2rtc-task'
Write-Step "Tache '$TaskNameGo2rtc' enregistree."

# 6. Demarrage ordonne : EXO, Caddy puis go2rtc.
if (-not $SkipStart) {
    $previousPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $runExo = & schtasks.exe /Run /TN $TaskNameExo 2>&1
        if ($LASTEXITCODE -ne 0) {
            throw "Demarrage de la tache $TaskNameExo impossible : $runExo"
        }
        Write-Step "Tache '$TaskNameExo' demarree."
        Start-Sleep -Seconds 3
        $runCaddy = & schtasks.exe /Run /TN $TaskNameCaddy 2>&1
        if ($LASTEXITCODE -ne 0) {
            throw "Demarrage de la tache $TaskNameCaddy impossible : $runCaddy"
        }
        Write-Step "Tache '$TaskNameCaddy' demarree."
        Start-Sleep -Seconds 1
        $runGo2rtc = & schtasks.exe /Run /TN $TaskNameGo2rtc 2>&1
        if ($LASTEXITCODE -ne 0) {
            throw "Demarrage de la tache $TaskNameGo2rtc impossible : $runGo2rtc"
        }
        Write-Step "Tache '$TaskNameGo2rtc' demarree."
    } finally {
        $ErrorActionPreference = $previousPreference
    }
} else {
    Write-Step 'Demarrage ignore (-SkipStart).'
}

# 7. Approbation du certificat racine local Caddy.
if (-not $SkipTrust -and -not $SkipStart) {
    # Un premier appel HTTPS force Caddy a emettre le certificat local.
    $deadline = (Get-Date).AddSeconds(25)
    while ((Get-Date) -lt $deadline) {
        $rootCa = Join-Path $env:APPDATA 'Caddy\pki\authorities\local\root.crt'
        if (Test-Path -LiteralPath $rootCa) { break }
        $previousPreference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        & curl.exe -sk --max-time 2 https://exo.hal9000.local/health/live 2>&1 | Out-Null
        $ErrorActionPreference = $previousPreference
        Start-Sleep -Milliseconds 700
    }
    $rootCa = Join-Path $env:APPDATA 'Caddy\pki\authorities\local\root.crt'
    if (Test-Path -LiteralPath $rootCa) {
        $exportRoot = Join-Path $RepoRoot 'cache\caddy\root.crt'
        Copy-Item -LiteralPath $rootCa -Destination $exportRoot -Force
        $previousPreference = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        & $caddyExe trust 2>&1 | Out-Null
        $trustCode = $LASTEXITCODE
        if ($trustCode -eq 0) {
            Write-Step 'Certificat racine local Caddy approuve (caddy trust).'
        } else {
            # Repli : caddy trust echoue si keytool.exe (Java) est dans le PATH.
            Write-Warning "caddy trust a echoue (code $trustCode) : repli avec certutil."
            & certutil.exe -addstore -f Root $exportRoot 2>&1 | Out-Null
            $trustCode = $LASTEXITCODE
            if ($trustCode -eq 0) {
                Write-Step 'Certificat racine local Caddy approuve (certutil).'
            } else {
                Write-Warning "certutil -addstore a echoue (code $trustCode)."
            }
        }
        $ErrorActionPreference = $previousPreference
        Write-Step "Racine Caddy pour les clients : $exportRoot"
    } else {
        Write-Warning "CA locale Caddy introuvable : $rootCa"
    }
} elseif (-not $SkipTrust) {
    Write-Step 'Certificat racine : ignore (-SkipStart).'
} else {
    Write-Step 'Certificat racine : ignore (-SkipTrust).'
}

# 8. Controle de sante : proxy TLS local et API go2rtc.
$url = 'https://exo.hal9000.local/health/ready'
if (-not $SkipStart -and $WaitReadySeconds -gt 0) {
    $deadline = (Get-Date).AddSeconds($WaitReadySeconds)
    $ok = $false
    $lastMessage = ''
    while ((Get-Date) -lt $deadline) {
        try {
            $response = Invoke-WebRequest -Uri $url -UseBasicParsing -TimeoutSec 4
            if ($response.StatusCode -eq 200) {
                Write-Step "GET $url -> HTTP 200 $($response.Content)"
                $ok = $true
                break
            }
            $lastMessage = "HTTP $($response.StatusCode)"
        } catch {
            $lastMessage = $_.Exception.Message
        }
        Start-Sleep -Seconds 2
    }
    if (-not $ok) {
        Write-Warning "GET $url pas encore pret ($lastMessage). Voir D:\EXO\logs."
    }

    $go2rtcUrl = 'http://127.0.0.1:1984/api'
    $deadline = (Get-Date).AddSeconds($WaitReadySeconds)
    $go2rtcOk = $false
    $go2rtcLastMessage = ''
    while ((Get-Date) -lt $deadline) {
        try {
            $go2rtcResponse = Invoke-WebRequest -Uri $go2rtcUrl -UseBasicParsing -TimeoutSec 3
            if ($go2rtcResponse.StatusCode -eq 200) {
                Write-Step "GET $go2rtcUrl -> HTTP 200 $($go2rtcResponse.Content)"
                $go2rtcOk = $true
                break
            }
            $go2rtcLastMessage = "HTTP $($go2rtcResponse.StatusCode)"
        } catch {
            $go2rtcLastMessage = $_.Exception.Message
        }
        Start-Sleep -Seconds 1
    }
    if (-not $go2rtcOk) {
        Write-Warning "GET $go2rtcUrl pas encore pret ($go2rtcLastMessage)."
    }

    if ($tailscaleDnsName) {
        $tailscaleUrl = "https://$tailscaleDnsName/health/ready"
        try {
            $tailscaleResponse = Invoke-WebRequest -Uri $tailscaleUrl -UseBasicParsing -TimeoutSec 5
            if ($tailscaleResponse.StatusCode -eq 200) {
                Write-Step "GET $tailscaleUrl -> HTTP 200 (certificat local Caddy)."
            } else {
                Write-Warning "GET $tailscaleUrl -> HTTP $($tailscaleResponse.StatusCode)."
            }
        } catch {
            Write-Warning "GET $tailscaleUrl pas encore pret ($($_.Exception.Message))."
        }
    }

    $udp = Get-NetUDPEndpoint -LocalPort 8555 -ErrorAction SilentlyContinue
    if ($udp) {
        Write-Step "go2rtc : port UDP 8555 en ecoute."
    } else {
        Write-Warning 'go2rtc : aucun ecouteur UDP 8555 detecte.'
    }
}

Write-Step 'Installation terminee.'
Write-Step "Verifier : Invoke-WebRequest $url"
Write-Step 'Verifier go2rtc : Invoke-WebRequest http://127.0.0.1:1984/api'
Write-Step 'Verifier Tailscale : tailscale status ; https://<nom MagicDNS>/health/ready'
