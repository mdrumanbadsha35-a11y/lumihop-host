# Installs LumiHop Host, or updates it. It replaces Sunshine and keeps its settings and paired PCs.
#
#   irm https://raw.githubusercontent.com/mdrumanbadsha35-a11y/lumihop-host/master/install.ps1 | iex
#
# To go back, install Sunshine again. It replaces LumiHop Host in the same way.
& {
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'
    [Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

    $release = Invoke-RestMethod 'https://api.github.com/repos/mdrumanbadsha35-a11y/lumihop-host/releases/latest'
    $asset = $release.assets | Where-Object name -eq 'LumiHop-Host-x64.msi'
    if (-not $asset -or $asset.digest -notlike 'sha256:*') { throw 'The latest release has no installer.' }

    "Downloading LumiHop Host $($release.tag_name)..."
    $msi = Join-Path ([IO.Path]::GetTempPath()) "LumiHop-Host-$([guid]::NewGuid()).msi"
    $log = Join-Path ([IO.Path]::GetTempPath()) 'LumiHop-Host-install.log'
    try {
        Invoke-WebRequest $asset.browser_download_url -OutFile $msi -UseBasicParsing
        if ((Get-FileHash $msi -Algorithm SHA256).Hash -ne $asset.digest.Substring(7)) { throw 'The download is damaged. Try again.' }

        'Installing. Windows asks for permission. If you are connected to this PC with LumiHop or Moonlight, the stream stops for about a minute.'
        $process = Start-Process msiexec.exe -Verb RunAs -Wait -PassThru -ArgumentList "/i `"$msi`" /passive /norestart /l*v `"$log`""
        if ($process.ExitCode -notin 0, 3010) { throw "The installation failed with code $($process.ExitCode). Details are in $log" }
    }
    finally {
        Remove-Item $msi -ErrorAction SilentlyContinue
    }

    $service = Get-Service SunshineService -ErrorAction SilentlyContinue
    "LumiHop Host $($release.tag_name) is installed. Service: $(if ($service) { $service.Status } else { 'missing' })."
    if ($process.ExitCode -eq 3010) { 'Restart this PC to finish.' }
}
