$ErrorActionPreference = "Stop"

Push-Location $PSScriptRoot

try {
    $previous = ""

    while ($true) {
        $hash = (
            Get-FileHash package.json, extension.js |
                ForEach-Object { $_.Hash }
        ) -join ":"

        if ($hash -ne $previous) {
            $previous = $hash

            $vsix = Join-Path $env:TEMP `
                "winand-devtools-$([guid]::NewGuid()).vsix"

            try {
                Write-Host "[WinAnd] Updating extension..."

                & vsce.cmd package `
                    --allow-missing-repository `
                    --skip-license `
                    --out $vsix

                if ($LASTEXITCODE -ne 0) {
                    throw "Extension packaging failed."
                }

                & code --install-extension $vsix --force

                if ($LASTEXITCODE -ne 0) {
                    throw "Extension installation failed."
                }

                Write-Host "[WinAnd] Extension updated."
            }
            catch {
                Write-Warning $_
            }
            finally {
                Remove-Item $vsix -ErrorAction SilentlyContinue
            }
        }

        Start-Sleep -Seconds 2
    }
}
finally {
    Pop-Location
}