# Собирает релиз: поднимает версию, дописывает CHANGELOG, коммитит, ставит тег и пушит.
# Запуск:  .\release.cmd 0.1.3          (или с проверкой: .\release.cmd 0.1.3 -DryRun)
param(
    [Parameter(Mandatory = $true, Position = 0)][string]$Version,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$Version = $Version.TrimStart('v')
if ($Version -notmatch '^\d+\.\d+\.\d+$') {
    throw "Версия должна быть вида 0.1.3, получено: $Version"
}

$utf8 = New-Object System.Text.UTF8Encoding($false)

# --- 1. версия в app/version.py ---
$vf = Join-Path $root 'app\version.py'
$text = [IO.File]::ReadAllText($vf, [Text.Encoding]::UTF8)
$m = [regex]::Match($text, '__version__ = "([^"]+)"')
if (-not $m.Success) { throw "не нашёл __version__ в app/version.py" }
$old = $m.Groups[1].Value
if ($old -eq $Version) { throw "Версия уже $Version — сначала поменяй код" }
$text = [regex]::Replace($text, '__version__ = "[^"]+"', "__version__ = `"$Version`"")
if (-not $DryRun) { [IO.File]::WriteAllText($vf, $text, $utf8) }

# --- 2. запись в CHANGELOG.md ---
$cf = Join-Path $root 'CHANGELOG.md'
$cl = [IO.File]::ReadAllText($cf, [Text.Encoding]::UTF8)
if ($cl -notmatch [regex]::Escape("## [$Version]")) {
    $date = Get-Date -Format 'yyyy-MM-dd'
    $entry = "## [$Version] — $date`r`n`r`n### Изменено`r`n- (опиши, что поменялось)`r`n`r`n"
    $cl = [regex]::Replace($cl, '(?m)^# Changelog\r?\n\r?\n', "# Changelog`r`n`r`n$entry")
    if (-not $DryRun) { [IO.File]::WriteAllText($cf, $cl, $utf8) }
    Write-Host "CHANGELOG: добавлена запись $Version (не забудь описать изменения)"
}

Write-Host "версия: $old -> $Version"

if ($DryRun) {
    Write-Host 'dry-run: коммит, тег и пуш не выполнялись'
    return
}

# --- 3. коммит, тег, пуш ---
git add -A
git commit -m "release: $Version"
if ($LASTEXITCODE -ne 0) { throw "git commit не удался" }

git tag "v$Version"
if ($LASTEXITCODE -ne 0) { throw "git tag не удался" }

git push origin main
if ($LASTEXITCODE -ne 0) { throw "git push main не удался" }

git push origin "v$Version"
if ($LASTEXITCODE -ne 0) { throw "git push тега не удался" }

Write-Host ''
Write-Host "Готово: тег v$Version отправлен. Сборка займёт несколько минут:" -ForegroundColor Green
Write-Host "  https://github.com/Cagema/closet-music/actions"
Write-Host "  https://github.com/Cagema/closet-music/releases/latest"
