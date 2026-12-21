# Run with a dedicated, initialized USA game copy in the simulation folder.
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
$game = Join-Path $PSScriptRoot 'simulation'
$binary = Join-Path $game 'MOHEuropeanAssault.exe'
$config = Join-Path $PSScriptRoot 'simulation.ini'
foreach ($item in @($binary, $config, "$game\game\default.xbe", "$game\xboxdata\Partition1.img")) {
    if (!(Test-Path -LiteralPath $item -PathType Leaf)) { throw "Missing $item" }
}
$server = Start-Process -FilePath "$PSScriptRoot\lan_server.exe" -ArgumentList 'simulation.ini' -WorkingDirectory $PSScriptRoot -NoNewWindow -PassThru
$worker = $null
try {
    $env:MOHEA_NET = 'simulation'
    $env:MOHEA_SERVER_INI = $config
    $env:MOHEA_WINDOWED = '1'
    $env:RECOMP_GPU_RES = '854x480'
    $env:RECOMP_WINDOW_SCALE = '1'
    while (!$server.WaitForExit(700)) {
        $worker = Start-Process -FilePath $binary -WorkingDirectory $game -WindowStyle Hidden -PassThru
        while (!$worker.WaitForExit(500) -and !$server.HasExited) {}
        if ($server.HasExited) { break }
        if ($worker.ExitCode -ne 0) { throw "Simulation failed with exit code $($worker.ExitCode)" }
    }
} finally {
    if ($worker -and !$worker.HasExited) { $worker.Kill() }
    if (!$server.HasExited) { $server.Kill() }
}
