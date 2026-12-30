# tools/toolchain.ps1 -- the ONE place that finds the JDK, Android build-tools,
# android.jar and the signing keystore. Dot-sourced by ui_build.ps1,
# ui_deploy_local.ps1, d1_iterate.ps1 and d6_deploy.ps1.
#
# Kept ASCII-only on purpose: PowerShell 5.1 reads a BOM-less .ps1 as ANSI (GBK on
# this box) and a UTF-8 Chinese comment can swallow the following newline.
#
# Precedence for every entry: explicit -Like parameter (set by the caller before
# dot-sourcing) > environment variable > auto-probe > the developer's own machine
# default (kept so this machine keeps building unchanged).
# Resolution failure throws with the variable name to set -- never a silent fallback.

$ARC_DEV_DEFAULTS = @{
    Jdk     = 'D:\jdk17-temurin\jdk-17.0.20.1+1'
    Sdk     = 'D:\android-sdk'
    Keystore = 'D:\arc-work\keys\practice.keystore'
    KeystoreAlt = 'E:\arc-work\d1\practice.keystore'
}

function Resolve-ArcExe {
    param([string]$Name, [string]$Hint)
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Test-ArcJdkOk {
    param([string]$JavacPath)
    if (-not $JavacPath -or -not (Test-Path $JavacPath)) { return $false }
    # d8 and apksigner need Java 11+. A global JAVA_HOME pointing at JDK 8 is common
    # on this box (other projects use it), so an unvalidated probe is not safe.
    $v = (& $JavacPath -version 2>&1 | Select-Object -First 1)
    if ("$v" -match '(\d+)(\.\d+)?') {
        $major = [int]$Matches[1]
        if ($major -eq 1) { $major = 0 }
        return $major -ge 11
    }
    return $false
}

function Resolve-ArcJdk {
    # Deliberately ignores $env:JAVA_HOME: it may point at a JDK 8 used by other work.
    foreach ($c in @($env:ARC_JDK_HOME)) {
        if ($c -and (Test-ArcJdkOk (Join-Path $c 'bin\javac.exe'))) { return (Resolve-Path $c).Path }
    }
    $jc = Resolve-ArcExe 'javac.exe' ''
    if ($jc -and (Test-ArcJdkOk $jc)) { return (Split-Path -Parent (Split-Path -Parent $jc)) }
    $d = $ARC_DEV_DEFAULTS.Jdk
    if (Test-Path (Join-Path $d 'bin\javac.exe')) {
        Write-Warning "JDK found only via the developer default $d - set ARC_JDK_HOME on other machines"
        return $d
    }
    throw "JDK 17 not found. Set ARC_JDK_HOME to a JDK whose bin\ contains javac.exe (needs 11+ for d8)."
}

function Resolve-ArcSdk {
    param([string]$Forced)
    foreach ($c in @($Forced, $env:ARC_ANDROID_SDK, $env:ANDROID_HOME, $env:ANDROID_SDK_ROOT)) {
        if ($c -and (Test-Path $c)) { return (Resolve-Path $c).Path }
    }
    $d = $ARC_DEV_DEFAULTS.Sdk
    if (Test-Path $d) {
        Write-Warning "Android SDK found only via the developer default $d - set ANDROID_HOME on other machines"
        return $d
    }
    throw "Android SDK not found. Set ANDROID_HOME (or ARC_ANDROID_SDK) to the SDK root."
}

function Resolve-ArcNewest {
    param([string]$Root, [string]$Want)
    if (-not (Test-Path $Root)) { return $null }
    $dirs = Get-ChildItem $Root -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -like "$Want*" } | Sort-Object Name
    if (-not $dirs) { return $null }
    return $dirs[-1].FullName
}

function Resolve-ArcToolchain {
    param(
        [string]$Keystore = ''
    )
    $jdk = Resolve-ArcJdk -Forced $env:ARC_JDK_HOME
    $sdk = Resolve-ArcSdk -Forced ''

    $bt = if ($env:ARC_BUILD_TOOLS) { $env:ARC_BUILD_TOOLS } else { Resolve-ArcNewest (Join-Path $sdk 'build-tools') '35' }
    if (-not $bt -or -not (Test-Path (Join-Path $bt 'lib\d8.jar'))) {
        $bt = Resolve-ArcNewest (Join-Path $sdk 'build-tools') ''
    }
    if (-not $bt) { throw "No build-tools under $sdk\build-tools. Install build-tools 35.0.0 via sdkmanager." }

    $plat = if ($env:ARC_PLATFORM) { $env:ARC_PLATFORM } else { Resolve-ArcNewest (Join-Path $sdk 'platforms') 'android-35' }
    if (-not $plat) { $plat = Resolve-ArcNewest (Join-Path $sdk 'platforms') 'android-' }
    if (-not $plat) { throw "No platforms under $sdk\platforms. Install platform android-35 via sdkmanager." }
    $ajar = Join-Path $plat 'android.jar'
    if (-not (Test-Path $ajar)) { throw "android.jar missing at $ajar" }

    $ks = $Keystore
    if (-not $ks) { $ks = $env:ARC_KEYSTORE }
    if (-not $ks) {
        foreach ($c in @($ARC_DEV_DEFAULTS.Keystore, $ARC_DEV_DEFAULTS.KeystoreAlt)) {
            if (Test-Path $c) { $ks = $c; break }
        }
    }
    if (-not $ks) {
        throw "No signing keystore. Generate your own: keytool -genkeypair -keystore my.keystore -alias me -validity 10000 -keyalg RSA -keysize 2048 ; then set ARC_KEYSTORE and put its passphrase in tools/keystore.local.ps1 as `$ARC_KEYPASS."
    }

    return [pscustomobject]@{
        Jdk         = $jdk
        Java        = Join-Path $jdk 'bin\java.exe'
        Javac       = Join-Path $jdk 'bin\javac.exe'
        Sdk         = $sdk
        BuildTools  = $bt
        AndroidJar  = $ajar
        Keystore    = $ks
    }
}
